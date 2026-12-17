// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PredictsTransformProbe.h"

#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceTestWorlds.h"
#include "Components/AudioComponent.h"
#include "Containers/Set.h"
#include "Entity.h"
#include "EntityMassHelper.h"
#include "EntityTestUtils.h"
#include "EntityVerseEngineSubsystem.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "GameFramework/WorldSettings.h"
#include "HAL/IConsoleManager.h"
#include "IVersePredictsModule.h"
#include "Light/MassEngineLightFragments.h"
#include "Audio/MassEngineActiveSoundFragments.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityView.h"
#include "Math/Transform.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "MassEngineRenderPoseFragments.h"
#include "MeshEntityComponent.h"
#include "MeshEntityComponentBaseImpl.h"
#include "Misc/AutomationTest.h"
#include "Misc/CString.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Optional.h"
#include "Net/Core/PropertyConditions/PropertyConditions.h"
#include "Net/ReplicatedMovementHandler.h"
#include "Origin.h"
#include "ReplicationEntityComponent.h"
#include "SceneGraphMassCVarNames.h"
#include "SimulationEntity.h"
#include "SoundComponent.h"
#include "SphereLightEntityComponent.h"
#include "SpatialMath/Transform.h"
#include "Tests/EnsureScope.h"
#include "Tests/NetTestHelpers.h"
#include "TransformEntityComponent.h"
#include "UObject/ObjectKey.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseEvent.h"
#include "VerseExecution.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace CadenceSceneGraphTests
{

// What both transform suites share.
// Every wait and every expectation is written against the server clock, in seconds: ticks
// and frames differ between a server and its clients and between the two Cadence tick models,
// and the client's predicted clock may run ahead of or behind wall time.
// The late correction makes a client resimulate from a chosen depth under either model.
// Under Fixed Tick a client that predicts right never resimulates on its own.
class FTransformSpecBase : public UE::Cadence::Tests::FSpecBase
{
public:
	explicit FTransformSpecBase(const FString& InName)
		: UE::Cadence::Tests::FSpecBase(InName)
	{
	}

	// How often a spec hands the client a late correction,
	// and how far behind the head it lands: deeper than a landing trails the head by.
	static constexpr double CorrectionEverySeconds = 0.33;
	static constexpr double CorrectionSecondsBack = 0.5;
	// Positions are compared within what the longest frames can move between a measurement
	// and the state it is compared to: the slot's frame, the landing's frame and the lag's jitter on each side.
	static constexpr double ToleranceSeconds = 4.0 * UE::Cadence::Tests::FFrameTimes::MaxSeconds;
	// Frames each side holds its packets back under Cadence, so a correction rewinds several frames.
	static constexpr uint32 LagFrames = 4;

	// Seconds the server world has simulated.
	double ServerSeconds() const
	{
		return Fixture.ServerContext.World->GetTimeSeconds();
	}

	// Ticks the worlds until the server clock advanced by Seconds.
	void TickForSeconds(double Seconds)
	{
		TickForSeconds(Seconds, []() {});
	}

	// Ticks the worlds until the server clock advanced by Seconds, OnTick after each tick.
	void TickForSeconds(double Seconds, TFunctionRef<void()> OnTick)
	{
		const double Until = ServerSeconds() + Seconds;
		for (int32 Guard = MaxTicksFor(Seconds); ServerSeconds() < Until && Guard > 0; --Guard)
		{
			Fixture.Tick();
			OnTick();
		}
	}

	// Ticks until Predicate holds, giving up once MaxSeconds of server time passed.
	// Returns the predicate's last value.
	bool TickUntilWithin(TFunctionRef<bool()> Predicate, double MaxSeconds)
	{
		return TickUntilWithin(Predicate, MaxSeconds, []() {});
	}

	// The same, OnTick after each tick.
	bool TickUntilWithin(TFunctionRef<bool()> Predicate, double MaxSeconds, TFunctionRef<void()> OnTick)
	{
		const double Until = ServerSeconds() + MaxSeconds;
		for (int32 Guard = MaxTicksFor(MaxSeconds); Guard > 0; --Guard)
		{
			if (Predicate())
			{
				return true;
			}
			if (ServerSeconds() >= Until)
			{
				break;
			}
			Fixture.Tick();
			OnTick();
		}
		return Predicate();
	}

	// The fixture under the Describe's Cadence mode, with Iris replication,
	// Predicts on, and the server and the client drawing their frame times separately,
	// as two processes do: an expectation that holds only with equal frames fails here.
	bool SetUpFixture(FSetupEntityNetTests& SetupNetTests)
	{
		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		if (!TestNotNull(TEXT("Verse.Predicts.Enabled cvar exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"))))
		{
			return false;
		}
		// Through the fixture's scoped cvars: at teardown they unset the priority they raised,
		// so a later spec can still scope the cvar at a lower priority.
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);
		Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformRead"), 0);
		Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformWrite"), 0);
		// The replays here read a transform under the origin its frame followed: the switch is set, whatever the environment holds.
		Fixture.CVars.SetInt(TEXT("cadence.StateCache.RestoreDependentTransforms"), 1);
		const IConsoleVariable* RestoreDependentsCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.StateCache.RestoreDependentTransforms"));
		if (!TestNotNull(TEXT("cadence.StateCache.RestoreDependentTransforms exists"), RestoreDependentsCVar))
		{
			return false;
		}
		if (!TestTrue(TEXT("cadence.StateCache.RestoreDependentTransforms reads 1"), RestoreDependentsCVar->GetInt() == 1))
		{
			return false;
		}
		/** The replays here reach half a second behind the newest landing on top of the client's lead: deeper than the default depth. */
		Fixture.CVars.SetString(TEXT("cadence.History.MaxResimDepthTime"), TEXT("1.5"));
		Fixture.LagFrames = LagFrames;
		Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::VariableIndependent);

		UE::Cadence::Tests::FFixtureOptions Options = FixtureOptions();
		Options.OnWorldsCreated = [&SetupNetTests](UE::Net::FTestWorlds& TestWorld) { SetupNetTests.OnTestWorldCreated(TestWorld); };
		return Fixture.SetUp(*this, Options);
	}

	// Shutting the worlds down cancels the probes' subscriptions outside a server GWorld scope,
	// so Predicts ensures IsServerWorld(GWorld) in ServerUnregisterPredictsFunc
	// once per <predicts> subscription (see PredictsInputDispatchTest).
	// Predicts keeps per-client state with no per-world cleanup, so drop it or the destroyed test worlds leak.
	void TearDownFixture(FSetupEntityNetTests& SetupNetTests)
	{
		FEnsureScope IgnoreTeardownUnregisterEnsure([](const FEnsureHandlerArgs& Args)
		{
			return FCStringAnsi::Strstr(Args.Expression, "IsServerWorld(GWorld)") != nullptr;
		});
		Fixture.TearDown();
		VersePredicts().ResetAllDataAndCallbacks();
		SetupNetTests.AfterEach();
	}

	// A spec that places or plays a UAudioComponent needs its sound presented through one, which a game world does with Mass audio off.
	// A sound picks its presentation when it initializes, so this comes before the server gives the sound.
	// False, the error added, when the cvar did not take the value.
	bool PresentSoundsThroughAudioComponents()
	{
		Fixture.CVars.SetInt(UE::SceneGraphConfig::MassAudioEnabledCVarName, 0);
		const IConsoleVariable* MassAudioCVar = IConsoleManager::Get().FindConsoleVariable(UE::SceneGraphConfig::MassAudioEnabledCVarName);
		if (!TestNotNull(*FString::Printf(TEXT("%s exists"), UE::SceneGraphConfig::MassAudioEnabledCVarName), MassAudioCVar))
		{
			return false;
		}
		return TestFalse(FString::Printf(TEXT("%s reads false"), UE::SceneGraphConfig::MassAudioEnabledCVarName), MassAudioCVar->GetBool());
	}

	// A spec that reads a light's Mass entity needs the light presented through Mass, which a game world does with Mass lights on.
	// A light picks its presentation when it initializes, so this comes before the server gives the light.
	// False, the error added, when the cvar did not take the value.
	bool PresentLightsThroughMass()
	{
		Fixture.CVars.SetInt(UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, 1);
		const IConsoleVariable* MassLightsCVar = IConsoleManager::Get().FindConsoleVariable(UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName);
		if (!TestNotNull(*FString::Printf(TEXT("%s exists"), UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName), MassLightsCVar))
		{
			return false;
		}
		return TestTrue(FString::Printf(TEXT("%s reads true"), UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName), MassLightsCVar->GetBool());
	}

	// Runs Call under World's GWorld and simulation entity scope, the way a spec reaches a probe's native-callable.
	void CallOn(UWorld* World, TFunctionRef<void()> Call)
	{
		UE::Cadence::Tests::FScopedGWorld ScopedGWorld(World);
		verse::simulation_entity* Sim = ASimulationEntity::GetSimulationEntity(World, World->PersistentLevel);
		UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), Sim);
		Call();
	}

	// A server state for Probe's predicted vars SecondsBack behind the head,
	// unlike what the client predicted, as a dropped-then-resent Predicts payload would be:
	// the client's state cache queues a resimulation from that slot.
	void CorrectPredictedVarsSecondsBehindHead(verse::predicts_transform_probe* Probe, double SecondsBack)
	{
		UWorld* ClientWorld = Fixture.ClientContext.World;
		const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
		const TOptional<uint64> Frame = StateCache != nullptr ? SlotSecondsBehindHead(*StateCache, ClientWorld, SecondsBack) : TOptional<uint64>();
		if (Frame.IsSet())
		{
			CorrectPredictedVarsAtFrame(Probe, Frame.GetValue());
		}
	}

	// The same server state at the client frame a test names.
	void CorrectPredictedVarsAtFrame(verse::predicts_transform_probe* Probe, uint64 Frame)
	{
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		TArray<uint8> Bytes;
		if (StateCache != nullptr && Probe != nullptr && StateCache->ReadOpaqueState(Probe, Frame, Bytes) && !Bytes.IsEmpty())
		{
			// Another value than the client predicted for the first var: a divergence whatever the thresholds.
			Bytes[0] ^= 0x01;
			StateCache->TryConsumeAuthoritativeOpaqueState(Probe, Frame, Bytes);
		}
	}

	// The client slot SecondsBack behind the head.
	// Under the variable frame each slot records the clock its frame ran at; Fixed Tick records none,
	// and a slot there is one physics step, so the depth converts through the step.
	static TOptional<uint64> SlotSecondsBehindHead(const UCadenceStateCacheSubsystem& StateCache, UWorld* ClientWorld, double SecondsBack)
	{
		const uint64 Head = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld);
		if (UCadenceSubsystem::IsVariableFrame(ClientWorld))
		{
			const double HeadSeconds = ClientWorld->GetTimeSeconds();
			for (uint64 Frame = Head; Frame > 0 && Head - Frame < static_cast<uint64>(UE::Cadence::HistoryFrames); --Frame)
			{
				const FCadenceFrameMeta* Meta = StateCache.FindFrameMeta(Frame);
				if (Meta != nullptr && Meta->FrameDt > 0.0 && Meta->TimeSeconds <= HeadSeconds - SecondsBack)
				{
					return Frame;
				}
			}
			return TOptional<uint64>();
		}
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
		const uint64 FramesBack = StepSeconds > 0.0 ? static_cast<uint64>(FMath::RoundToDouble(SecondsBack / StepSeconds)) : 0;
		return (FramesBack > 0 && Head > FramesBack) ? TOptional<uint64>(Head - FramesBack) : TOptional<uint64>();
	}

private:
	// A bound on the ticks Seconds can take at the shortest frames,
	// so a stalled clock ends a wait instead of hanging it.
	static int32 MaxTicksFor(double Seconds)
	{
		return static_cast<int32>(Seconds / UE::Cadence::Tests::FFrameTimes::MinSeconds) + 60;
	}
};

// What a SceneGraph child's global transform holds at the instant a Cadence rewind restored its parent on the client.
// The parent is a predicted mover, so a rewind restores it to an older position and the replay moves it again.
// The restore sets the parent's own transform and signals its dependents, and a replayed frame runs no transform graph,
// so a child's cached global keeps the last forward value until a game-thread getter read heals it.
// The client probe's first replayed run after a rewind observes the child before anything in that run moves.
BEGIN_DEFINE_CADENCE_SPEC(FTransformTests, FTransformSpecBase, "Cadence.SceneGraph.Transform", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	// The locations one client run of the probe saw.
	// The child's direct read comes first, so no getter heal precedes it.
	struct FObservation
	{
		uint64 Frame = 0;
		FVector ParentGlobal = FVector::ZeroVector;
		FVector ChildDirectGlobal = FVector::ZeroVector;
		FVector ChildGetterGlobal = FVector::ZeroVector;
	};

	FSetupEntityNetTests SetupNetTests;

	verse::entity* ServerParentEntity = nullptr;
	verse::entity* ServerChildEntity = nullptr;
	verse::predicts_transform_probe* ServerProbe = nullptr;
	verse::predicts_transform_probe* ClientProbe = nullptr;
	verse::transform_component* ClientParentTransform = nullptr;
	verse::transform_component* ClientChildTransform = nullptr;

	// The state the last forward run before the observed rewind left behind, the first replayed run after it,
	// the state the forward run after that left, and the state once the frame holding that forward run completed.
	TOptional<FObservation> ForwardBeforeRewind;
	TOptional<FObservation> FirstResimulated;
	TOptional<FObservation> AfterFrame;
	TOptional<FObservation> LastForward;
	bool bPreviousRunResimulating = false;
	bool bForwardRunAfterResim = false;
	double NextCorrectionSeconds = 0.0;

	// Moves of the parent between the end of a forward run and the start of the next with no replay in between:
	// neither the handler nor a replay made them, so only the stock apply at head can have.
	// Counted while bCountHeadMoves is set, along with the replayed runs seen.
	bool bCountHeadMoves = false;
	int32 HeadMovesWithoutResim = 0;
	int32 ResimulatedRunsWhileCounting = 0;
	FString HeadMoveSummary;

	// The largest head correction a resim report attributed to the parent
	// while subscribed: what a replay, not the stock apply, moved it by.
	FDelegateHandle ResimReportHandle;
	int32 ResimReports = 0;
	double ParentHeadCorrectionCm = 0.0;

	static constexpr double MaxSetupSeconds = 5.0;
	// Past the first rewinds after engaging: those map every landing onto the oldest slot
	// and reach back to the entities' first frames.
	static constexpr double SettleSeconds = 1.0;
	static constexpr double MaxRewindSeconds = 10.0;
	// Time a mover that stopped is watched for how its corrections arrive.
	static constexpr double IdleSeconds = 1.0;
	// How far the server moves the idle mover by itself, well past the correction thresholds.
	static constexpr double ServerNudgeX = 200.0;
	// Off the positions the probe finds its targets at,
	// so the parent's handler never reads the child and nothing registers it.
	const FVector ChildLocalOffset = FVector(0.0, 50.0, 0.0);

	// Server and one client under Cadence.
	// The server has a replicated parent entity carrying a transform
	// and the transform probe told to move its own entity, a predicted mover the client's state cache tracks
	// and whose rewind restores an older position, and under it a replicated child entity at ChildLocalOffset.
	// With bProbeOnChild the child carries a probe too,
	// so the client's state cache tracks the child's transform as well as the parent's.
	bool SetUpWorlds(bool bProbeOnChild)
	{
		ServerParentEntity = nullptr;
		ServerChildEntity = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		ClientParentTransform = nullptr;
		ClientChildTransform = nullptr;
		ForwardBeforeRewind.Reset();
		FirstResimulated.Reset();
		AfterFrame.Reset();
		LastForward.Reset();
		bPreviousRunResimulating = false;
		bForwardRunAfterResim = false;
		bCountHeadMoves = false;
		HeadMovesWithoutResim = 0;
		ResimulatedRunsWhileCounting = 0;
		HeadMoveSummary.Reset();
		ResimReports = 0;
		ParentHeadCorrectionCm = 0.0;

		if (!SetUpFixture(SetupNetTests))
		{
			return false;
		}
		// Every rewind here must be a real replay:
		// aligned-and-skipped resims would leave only the alignment step to observe.
		Fixture.CVars.SetInt(TEXT("cadence.Resim.SkipWithinCm"), 0);
		// The observations read the child through its getter inside the handler, a client <predicts> read:
		// tracked, it would get the child restored at the rewind, the very thing the untracked spec observes the absence of.
		Fixture.CVars.SetInt(TEXT("cadence.StateCache.TrackPredictedReads"), 0);

		{
			// Predicts reads GWorld to tell server from client, and the probes are server objects.
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);

			verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
			if (!TestNotNull(TEXT("Fixture setup: server simulation entity"), ServerSim))
			{
				return false;
			}
			ServerParentEntity = FEntityAutomationAccess::CreateEntity(ServerSim);
			if (!TestNotNull(TEXT("Fixture setup: parent entity"), ServerParentEntity))
			{
				return false;
			}
			// Replicated, so the client owns the probe object a replicated <predicts> handler's Self resolves to,
			// and with it the entity transform the client's state cache tracks and rewinds.
			UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerParentEntity);
			ServerParentEntity->CreateComponentNative<verse::transform_component>();
			ServerProbe = ServerParentEntity->CreateComponentNative<verse::predicts_transform_probe>();

			ServerChildEntity = FEntityAutomationAccess::CreateEntity(ServerParentEntity);
			if (!TestNotNull(TEXT("Fixture setup: child entity"), ServerChildEntity))
			{
				return false;
			}
			UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerChildEntity);
			ServerChildEntity->CreateComponentNative<verse::transform_component>()->SetLocalFTransform(FTransform(ChildLocalOffset));
			if (bProbeOnChild)
			{
				ServerChildEntity->CreateComponentNative<verse::predicts_transform_probe>();
			}
		}
		// Before Predicts first carries the probe's vars to the client,
		// so the client moves the parent from its first run.
		CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetMovesSelf(verse::FExecutionContext::GetActiveContext(), true); });

		const bool bEngaged = TickUntilWithin([this]()
		{
			return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World) != nullptr;
		}, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: Cadence engaged on the server and the client within %.0f s"), MaxSetupSeconds), bEngaged))
		{
			return false;
		}

		// Both entities must replicate, Predicts must deliver the handlers (batched every 0.1 s)
		// and the client must move the parent,
		// and the state cache must have picked the entities up from the replayed handlers' owners.
		const bool bClientReady = TickUntilWithin([this, bProbeOnChild]()
		{
			FindClientObjects();
			const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			return ClientProbe != nullptr && ClientParentTransform != nullptr && ClientChildTransform != nullptr && StateCache != nullptr
				&& ClientProbe->CountAccesses(EPredictedTransformTarget::SelfWrite, /*bResimulating*/ false) > 0
				&& StateCache->IsTracked(ClientParentTransform)
				&& (!bProbeOnChild || StateCache->IsTracked(ClientChildTransform));
		}, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client has both entities, moves the parent from the <predicts> handler and tracks the parent%s within %.0f s.\n%s"),
			bProbeOnChild ? TEXT(" and the child") : TEXT(""), MaxSetupSeconds, ClientProbe ? *ClientProbe->Dump() : TEXT("<no client probe>")), bClientReady))
		{
			return false;
		}
		if (!TestTrue(TEXT("Fixture setup: the client child is under the client parent"), ClientChildTransform->GetEntity()->GetParentNative() == ClientParentTransform->GetEntity()))
		{
			return false;
		}

		TickForSeconds(SettleSeconds);
		ClientProbe->OnRunBegin = [this](uint64 Frame, bool bResimulating) { ObserveRunBegin(Frame, bResimulating); };
		ClientProbe->OnRunEnd = [this](uint64 Frame, bool bResimulating) { ObserveRunEnd(Frame, bResimulating); };
		NextCorrectionSeconds = ServerSeconds();
		return true;
	}

	void FindClientObjects()
	{
		if (!Fixture.TestWorld.IsValid())
		{
			return;
		}
		if (ServerParentEntity != nullptr && (ClientProbe == nullptr || ClientParentTransform == nullptr))
		{
			if (verse::entity* ClientParent = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerParentEntity, Fixture.ClientId))
			{
				ClientProbe = ClientParent->GetComponentByType<verse::predicts_transform_probe>();
				ClientParentTransform = ClientParent->GetComponentByType<verse::transform_component>();
			}
		}
		if (ServerChildEntity != nullptr && ClientChildTransform == nullptr)
		{
			if (verse::entity* ClientChild = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerChildEntity, Fixture.ClientId))
			{
				ClientChildTransform = ClientChild->GetComponentByType<verse::transform_component>();
			}
		}
	}

	// The child's direct read first: the getters heal a pending parent change,
	// and the value before the heal is the point.
	// Inside a handler run the child's getter read is a client <predicts> read, left untracked by the fixture's cvar.
	FObservation Observe(uint64 Frame) const
	{
		FObservation Seen;
		Seen.Frame = Frame;
		Seen.ChildDirectGlobal = ClientChildTransform->GetGlobalFTransformDirect().GetLocation();
		Seen.ParentGlobal = ClientParentTransform->GetGlobalFTransform().GetLocation();
		Seen.ChildGetterGlobal = ClientChildTransform->GetGlobalFTransform().GetLocation();
		return Seen;
	}

	// Called at the start of every client run of the probe, before it moves anything.
	// A rewind shows as the first resimulated run after forward ones.
	// A rewind that restored the parent where it already stood shows nothing about the child,
	// so it is skipped and the next one observed.
	void ObserveRunBegin(uint64 Frame, bool bResimulating)
	{
		const bool bFirstResimulated = bResimulating && !bPreviousRunResimulating;
		if (bCountHeadMoves && bResimulating)
		{
			++ResimulatedRunsWhileCounting;
		}
		if (bCountHeadMoves && !bResimulating && !bPreviousRunResimulating && LastForward.IsSet())
		{
			const FVector Parent = ClientParentTransform->GetGlobalFTransform().GetLocation();
			if (!Parent.Equals(LastForward->ParentGlobal))
			{
				++HeadMovesWithoutResim;
				if (HeadMovesWithoutResim <= 6)
				{
					HeadMoveSummary += FString::Printf(TEXT(" [frame %llu: %s to %s]"), (unsigned long long)Frame, *LastForward->ParentGlobal.ToString(), *Parent.ToString());
				}
			}
		}
		bPreviousRunResimulating = bResimulating;
		if (bFirstResimulated && LastForward.IsSet() && !FirstResimulated.IsSet())
		{
			const FObservation Seen = Observe(Frame);
			if (!Seen.ParentGlobal.Equals(LastForward->ParentGlobal))
			{
				ForwardBeforeRewind = LastForward;
				FirstResimulated = Seen;
			}
		}
	}

	// Called at the end of every client run of the probe, after it moved the parent:
	// what a forward run leaves behind is the state a rewind then departs from.
	void ObserveRunEnd(uint64 Frame, bool bResimulating)
	{
		if (bResimulating)
		{
			return;
		}
		LastForward = Observe(Frame);
		bForwardRunAfterResim |= FirstResimulated.IsSet();
	}

	// Ticks until a client rewind that moved the parent was observed
	// and a forward run followed it, then reads the state the frame holding that forward run left.
	// A late correction every CorrectionEverySeconds rewinds the client CorrectionSecondsBack whatever the tick model:
	// under Fixed Tick a client predicting the mover right never resimulates on its own.
	bool TickUntilRewindObserved()
	{
		const bool bObserved = TickUntilWithin([this]()
		{
			if (ServerSeconds() >= NextCorrectionSeconds)
			{
				CorrectPredictedVarsSecondsBehindHead(ClientProbe, CorrectionSecondsBack);
				NextCorrectionSeconds += CorrectionEverySeconds;
			}
			return FirstResimulated.IsSet() && bForwardRunAfterResim;
		}, MaxRewindSeconds);
		if (!TestTrue(FString::Printf(TEXT("a client rewind moved the parent and a forward run followed within %.0f s\n%s"), MaxRewindSeconds, *ClientProbe->Dump()), bObserved))
		{
			return false;
		}
		AfterFrame = Observe(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World));
		AddInfo(FString::Printf(TEXT("after forward frame %llu: parent %s, child %s; first replayed run of frame %llu: parent %s, child direct %s, getter %s; the next forward run (frame %llu) left the parent at %s; after its frame: parent %s, child direct %s, getter %s"),
			(unsigned long long)ForwardBeforeRewind->Frame, *ForwardBeforeRewind->ParentGlobal.ToString(), *ForwardBeforeRewind->ChildGetterGlobal.ToString(),
			(unsigned long long)FirstResimulated->Frame, *FirstResimulated->ParentGlobal.ToString(), *FirstResimulated->ChildDirectGlobal.ToString(), *FirstResimulated->ChildGetterGlobal.ToString(),
			(unsigned long long)LastForward->Frame, *LastForward->ParentGlobal.ToString(),
			*AfterFrame->ParentGlobal.ToString(), *AfterFrame->ChildDirectGlobal.ToString(), *AfterFrame->ChildGetterGlobal.ToString()));
		return true;
	}

	void TearDownWorlds()
	{
		if (ClientProbe != nullptr)
		{
			ClientProbe->OnRunBegin = nullptr;
			ClientProbe->OnRunEnd = nullptr;
		}
		if (ResimReportHandle.IsValid())
		{
			UE::Cadence::Reports::OnResim().Remove(ResimReportHandle);
			ResimReportHandle.Reset();
		}
		ServerParentEntity = nullptr;
		ServerChildEntity = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		ClientParentTransform = nullptr;
		ClientChildTransform = nullptr;
		TearDownFixture(SetupNetTests);
	}

END_DEFINE_CADENCE_SPEC(FTransformTests)

void FTransformTests::Define()
{
	AfterEach([this]()
	{
		TearDownWorlds();
	});

	DefineForEachCadenceMode([this]()
	{
		// A characterization of today's behaviour, not a requirement:
		// a change that propagates a restore to dependents would make the direct read heal at the rewind,
		// and should update this spec rather than be held back by it.
		It("untracked child heals on read", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false) || !TickUntilRewindObserved())
			{
				return;
			}
			const FObservation& Before = ForwardBeforeRewind.GetValue();
			const FObservation& Resimulated = FirstResimulated.GetValue();
			const FObservation& ForwardEnd = LastForward.GetValue();
			const FObservation& After = AfterFrame.GetValue();

			TestTrue(FString::Printf(TEXT("the direct read at the first replayed run (frame %llu) still holds the global the last forward frame left, %s, while the parent was restored from %s to %s; got %s"),
				(unsigned long long)Resimulated.Frame, *Before.ChildGetterGlobal.ToString(), *Before.ParentGlobal.ToString(), *Resimulated.ParentGlobal.ToString(), *Resimulated.ChildDirectGlobal.ToString()),
				Resimulated.ChildDirectGlobal.Equals(Before.ChildGetterGlobal));
			TestTrue(FString::Printf(TEXT("the getter read at the first replayed run is the restored parent plus the child's offset %s; got %s"),
				*(Resimulated.ParentGlobal + ChildLocalOffset).ToString(), *Resimulated.ChildGetterGlobal.ToString()),
				Resimulated.ChildGetterGlobal.Equals(Resimulated.ParentGlobal + ChildLocalOffset));
			// Cadence may move a tracked parent after the frame's last transform graph
			// (the variable frame's alignment step does),
			// so once the frame completed the child's cache holds the parent as the forward run left it,
			// until the next graph or a getter read heals it.
			TestTrue(FString::Printf(TEXT("once the frame of the next forward run completed (frame %llu) the direct read holds the parent as that run left it plus the offset %s; got %s"),
				(unsigned long long)After.Frame, *(ForwardEnd.ParentGlobal + ChildLocalOffset).ToString(), *After.ChildDirectGlobal.ToString()),
				After.ChildDirectGlobal.Equals(ForwardEnd.ParentGlobal + ChildLocalOffset));
			TestTrue(FString::Printf(TEXT("the getter read then heals to the current parent plus the offset %s; got %s"),
				*(After.ParentGlobal + ChildLocalOffset).ToString(), *After.ChildGetterGlobal.ToString()),
				After.ChildGetterGlobal.Equals(After.ParentGlobal + ChildLocalOffset));
		});

		// A tracked child is restored right after its parent,
		// and the restore reads the child's local through the healing getter.
		It("tracked child heals on restore", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ true) || !TickUntilRewindObserved())
			{
				return;
			}
			const FObservation& Before = ForwardBeforeRewind.GetValue();
			const FObservation& Resimulated = FirstResimulated.GetValue();
			const FVector Expected = Resimulated.ParentGlobal + ChildLocalOffset;

			TestTrue(FString::Printf(TEXT("the direct read at the first replayed run (frame %llu) is already the restored parent plus the child's offset %s, the last forward global being %s; got %s"),
				(unsigned long long)Resimulated.Frame, *Expected.ToString(), *Before.ChildGetterGlobal.ToString(), *Resimulated.ChildDirectGlobal.ToString()),
				Resimulated.ChildDirectGlobal.Equals(Expected));
			TestTrue(FString::Printf(TEXT("the getter read agrees; got %s"), *Resimulated.ChildGetterGlobal.ToString()), Resimulated.ChildGetterGlobal.Equals(Expected));
		});

		// A predicted mover that stopped writing, which the server then moves on its own while the mover's last write
		// is still inside the ring: that landing disagrees with the idle client
		// and must be applied through a replay, not at head by the stock path.
		// Replays only on a judged divergence here,
		// so a declined landing cannot hide behind the per-frame replays of the always-resim cvar.
		// The stop itself converges first, through the predicted var's own landing.
		// A replay reports how far it moved each object's head pose.
		// The stock apply reports nothing, so the parent's largest reported head correction tells
		// which of the two carried the move.
		It("idle mover corrected by replay", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.ResimAlways"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetMovesSelf(verse::FExecutionContext::GetActiveContext(), false); });
			TickForSeconds(IdleSeconds);

			// Nothing predicted on the client knows of this move: only the landing carries it.
			verse::transform_component* ServerParentTransform = ServerParentEntity->GetComponentByType<verse::transform_component>();
			FTransform Nudged = ServerParentTransform->GetLocalFTransform();
			Nudged.AddToTranslation(FVector(ServerNudgeX, 0.0, 0.0));
			ServerParentTransform->SetLocalFTransform(Nudged);
			ResimReportHandle = UE::Cadence::Reports::OnResim().AddLambda([this](const FCadenceResimReport& Report)
			{
				++ResimReports;
				for (const FCadenceHeadCorrection& Correction : Report.HeadCorrections)
				{
					if (Correction.Object == ClientParentTransform)
					{
						ParentHeadCorrectionCm = FMath::Max(ParentHeadCorrectionCm, Correction.PosCm);
					}
				}
			});
			HeadMovesWithoutResim = 0;
			ResimulatedRunsWhileCounting = 0;
			HeadMoveSummary.Reset();
			bCountHeadMoves = true;
			TickForSeconds(IdleSeconds);
			bCountHeadMoves = false;
			UE::Cadence::Reports::OnResim().Remove(ResimReportHandle);
			ResimReportHandle.Reset();

			const double Tolerance = UE::CadenceSceneGraphTests::PredictedTransformTargets::WriteSpeedX * ToleranceSeconds;
			const FVector ServerParent = ServerParentEntity->GetComponentByType<verse::transform_component>()->GetGlobalFTransform().GetLocation();
			const FVector ClientParent = ClientParentTransform->GetGlobalFTransform().GetLocation();
			AddInfo(FString::Printf(TEXT("idle %.1f s after the server's %.0f-unit move: %d replayed runs, %d resim reports, the parent's largest reported head correction %.1f units, %d head moves without a replay%s"),
				IdleSeconds, ServerNudgeX, ResimulatedRunsWhileCounting, ResimReports, ParentHeadCorrectionCm, HeadMovesWithoutResim, *HeadMoveSummary));
			TestEqual(FString::Printf(TEXT("the parent never moved between two forward runs without a replay in between during the idle %.1f s: %d times it did%s\n%s"), IdleSeconds, HeadMovesWithoutResim, *HeadMoveSummary, *ClientProbe->Dump()), HeadMovesWithoutResim, 0);
			TestTrue(FString::Printf(TEXT("a replay carried the server's %.0f-unit move: the largest head correction a resim reported for the parent is %.1f units, within %.0f of it"), ServerNudgeX, ParentHeadCorrectionCm, Tolerance),
				ParentHeadCorrectionCm >= ServerNudgeX - Tolerance);
			TestTrue(FString::Printf(TEXT("the client's parent converged on the server's position within %.0f units: client %s, server %s"), Tolerance, *ClientParent.ToString(), *ServerParent.ToString()), FVector::Dist(ClientParent, ServerParent) <= Tolerance);
		});
	});
}

// Where what follows a corrected entity is drawn while render smoothing fades the correction out of view.
// The parent of the suite above is stopped and the server then moves it by itself.
// The landing reaches the idle client through a replay, which moves the parent at once.
// Render smoothing goes on showing it where it was, a render-only offset over its transform that fades.
// The offset is the parent's own, the error of its local transform.
// Whatever follows the parent, a child or an entity it is the origin of, tracked or not, is drawn with it.
// A spec reads where an entity is drawn the way what draws it does, through UE::SceneGraphAPI::GetRenderGlobalFTransform.
BEGIN_DEFINE_CADENCE_SPEC(FRenderSmoothingDependentTests, FTransformTests, "Cadence.SceneGraph.Transform.RenderSmoothing"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	// An entity beside the parent, not under it, whose global follows the parent through an origin, and its client transform.
	verse::entity* ServerDependentEntity = nullptr;
	verse::transform_component* ClientDependentTransform = nullptr;

	// Where the dependent is created, away from the parent and from the targets the probe looks for under its entity.
	const FVector DependentLocation = FVector(0.0, -150.0, 0.0);
	// How far the server turns the idle parent by itself, in degrees of yaw, well past the correction thresholds.
	static constexpr double ServerNudgeYawDegrees = 60.0;
	/** What the server adds to the idle parent's scale by itself, along the axis the child sits on. */
	const FVector ServerNudgeScale = FVector(0.0, 1.0, 0.0);
	// A half-life long against the time a spec takes to read the drawn poses: the offset it reads is close to the whole correction.
	static constexpr double SlowHalfLifeSeconds = 2.0;
	// Time a spec lets such an offset fade for before it reads it again: long enough for it to have shrunk well past any rounding.
	static constexpr double SlowFadeWatchSeconds = 0.25;
	// The half-life the fade spec watches a fade to its end with, and the time it gives the fade to end.
	static constexpr double FadeHalfLifeSeconds = 0.1;
	static constexpr double MaxFadeSeconds = 3.0;
	// Time everything stays at rest after the fade, for the spec to see the signals stop.
	static constexpr double RestSeconds = 0.25;
	// Two drawn poses that should coincide are compared within this, in units.
	static constexpr double DrawnTolerance = 0.01;

	// Where the child was drawn at the PostPhysics phase of the client world's last tick, the point of a frame a camera director evaluates at.
	// Unset in a frame whose world did not tick, as the fixed tick's render-only frames.
	TOptional<FVector> ChildDrawnInTick;
	FUpdateConnector ChildDrawnInTickRecorder;

	static FTransform Drawn(const verse::transform_component* Transform)
	{
		return UE::SceneGraphAPI::GetRenderGlobalFTransform(Transform->GetEntity());
	}

	static FTransform Simulated(const verse::transform_component* Transform)
	{
		return Transform->GetGlobalFTransformUntracked();
	}

	static FVector DrawnOffset(const verse::transform_component* Transform)
	{
		return Drawn(Transform).GetLocation() - Simulated(Transform).GetLocation();
	}

	// Whether render smoothing shows an offset of Transform's own on the client.
	bool ShowsOffset(const verse::transform_component* Transform) const
	{
		const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		FVector Translation;
		FQuat Rotation;
		FVector Scale;
		return StateCache != nullptr && StateCache->GetVisualOffset(Transform, Translation, Rotation, Scale);
	}

	bool IsTrackedOnClient(const verse::transform_component* Transform) const
	{
		const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		return StateCache != nullptr && StateCache->IsTracked(Transform);
	}

	// An entity beside the parent whose global follows the parent through an origin, replicated to the client.
	// Added while the parent still moves: its last predicted write must still be in the ring when the server moves it by itself.
	// False, the error added, when the client did not get the dependent following its own copy of the parent.
	bool AddOriginDependent()
	{
		{
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
			if (!TestNotNull(TEXT("Fixture setup: server simulation entity"), ServerSim))
			{
				return false;
			}
			ServerDependentEntity = FEntityAutomationAccess::CreateEntity(ServerSim);
			if (!TestNotNull(TEXT("Fixture setup: dependent entity"), ServerDependentEntity))
			{
				return false;
			}
			UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerDependentEntity);
			ServerDependentEntity->CreateComponentNative<verse::transform_component>()->SetLocalFTransform(FTransform(DependentLocation));
		}
		CallOn(Fixture.ServerContext.World, [this]()
		{
			ServerProbe->SetOriginEntity(verse::FExecutionContext::GetActiveContext()
				, TNonNullPtr<verse::entity>(ServerDependentEntity), TNonNullPtr<verse::entity>(ServerParentEntity));
		});

		const bool bFollows = TickUntilWithin([this]()
		{
			if (ClientDependentTransform == nullptr)
			{
				const verse::entity* ClientDependent = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerDependentEntity, Fixture.ClientId);
				ClientDependentTransform = ClientDependent != nullptr ? ClientDependent->GetComponentByType<verse::transform_component>() : nullptr;
			}
			return ClientDependentTransform != nullptr
				&& verse::transform_component::GetOriginParentEntity(ClientDependentTransform->GetEntity()) == ClientParentTransform->GetEntity();
		}, MaxSetupSeconds);
		return TestTrue(FString::Printf(TEXT("Fixture setup: the client has the dependent, its global following the client's parent through the origin, within %.0f s")
			, MaxSetupSeconds), bFollows);
	}

	// Stops the mover MoverProbe drives on the server and lets the client settle on where it stopped, render smoothing off.
	// The client ran on a little after the server stopped, and the correction that takes it back is to leave no offset.
	void StopMover(verse::predicts_transform_probe* MoverProbe)
	{
		// Replays on a judged divergence only, as the idle mover spec above: nothing but a move the server makes by itself rewinds anything.
		Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.ResimAlways"), 0);
		Fixture.CVars.SetInt(TEXT("cadence.RenderSmoothing.Enable"), 0);
		CallOn(Fixture.ServerContext.World, [MoverProbe]() { MoverProbe->SetMovesSelf(verse::FExecutionContext::GetActiveContext(), false); });
		TickForSeconds(IdleSeconds);
	}

	// Turns render smoothing on with HalfLifeSeconds for a position and for a rotation alike, whatever the defaults become.
	// The move the server makes by itself after this is the only thing that leaves an offset.
	void StartSmoothing(double HalfLifeSeconds)
	{
		const FString HalfLife = FString::SanitizeFloat(HalfLifeSeconds);
		Fixture.CVars.SetString(TEXT("cadence.RenderSmoothing.HalfLife"), *HalfLife);
		Fixture.CVars.SetString(TEXT("cadence.RenderSmoothing.AngularHalfLife"), *HalfLife);
		Fixture.CVars.SetString(TEXT("cadence.RenderSmoothing.MaxErrorCm"), TEXT("500"));
		Fixture.CVars.SetString(TEXT("cadence.RenderSmoothing.MinErrorScale"), TEXT("0.001"));
		Fixture.CVars.SetInt(TEXT("cadence.RenderSmoothing.Enable"), 1);
	}

	// The server moves the idle parent by Translation and turns it by Rotation, a move nothing predicted on the client knows of.
	// The worlds then tick until render smoothing shows an offset over the client's parent: the replay that carried the landing left it.
	// False, the error added, when none showed.
	bool MoveServerParentUntilOffsetShows(const FVector& Translation, const FQuat& Rotation)
	{
		verse::transform_component* ServerParentTransform = ServerParentEntity->GetComponentByType<verse::transform_component>();
		FTransform Moved = ServerParentTransform->GetLocalFTransform();
		Moved.AddToTranslation(Translation);
		Moved.SetRotation((Rotation * Moved.GetRotation()).GetNormalized());
		ServerParentTransform->SetLocalFTransform(Moved);

		const bool bShows = TickUntilWithin([this]() { return ShowsOffset(ClientParentTransform); }, MaxSetupSeconds);
		return TestTrue(FString::Printf(TEXT("Fixture setup: render smoothing shows an offset over the client's parent within %.0f s of the server moving it by itself\n%s"), MaxSetupSeconds, *ClientProbe->Dump()), bShows);
	}

	// The server's move along X carried to the client, with the parent still drawn at least half of it away from where the replay put it.
	// What is drawn with the parent is then drawn visibly away from where it is simulated.
	// False, the error added, otherwise.
	bool MoveServerParentUntilDrawnAway()
	{
		if (!MoveServerParentUntilOffsetShows(FVector(ServerNudgeX, 0.0, 0.0), FQuat::Identity))
		{
			return false;
		}
		const double DrawnAway = DrawnOffset(ClientParentTransform).Size();
		return TestTrue(FString::Printf(TEXT("Fixture setup: the parent is still drawn at least half of the server's %.0f-unit move away from where the replay put it, the offset halving every %.0f s; it is drawn %.1f units away"),
			ServerNudgeX, SlowHalfLifeSeconds, DrawnAway), DrawnAway >= ServerNudgeX / 2.0);
	}

	/** The server adds ServerNudgeScale to the idle parent's scale by itself, and the worlds tick until the client's parent is simulated at that scale and still drawn at least half of the change back toward the scale it had. */
	bool ScaleServerParentUntilDrawnBack()
	{
		verse::transform_component* ServerParentTransform = ServerParentEntity->GetComponentByType<verse::transform_component>();
		if (!TestNotNull(TEXT("Fixture setup: the server parent's transform"), ServerParentTransform))
		{
			return false;
		}
		const FVector ScaleBefore = Simulated(ClientParentTransform).GetScale3D();
		FTransform Scaled = ServerParentTransform->GetLocalFTransform();
		Scaled.SetScale3D(Scaled.GetScale3D() + ServerNudgeScale);
		ServerParentTransform->SetLocalFTransform(Scaled);
		const bool bShows = TickUntilWithin([this]() { return ShowsOffset(ClientParentTransform); }, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: render smoothing shows an offset over the client's parent within %.0f s of the server scaling it by itself\n%s"), MaxSetupSeconds, *ClientProbe->Dump()), bShows))
		{
			return false;
		}
		const FVector ScaleSimulated = Simulated(ClientParentTransform).GetScale3D();
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: the replay scaled the parent by what the server added, %s, within %.2f; its scale went from %s to %s"),
			*ServerNudgeScale.ToString(), DrawnTolerance, *ScaleBefore.ToString(), *ScaleSimulated.ToString()), (ScaleSimulated - ScaleBefore).Equals(ServerNudgeScale, DrawnTolerance)))
		{
			return false;
		}
		/** How much of the scale change is still to be drawn: one is all of it, zero none, and anything outside that range is a scale drawn past either end. */
		const FVector ScaleDrawn = Drawn(ClientParentTransform).GetScale3D();
		const double Remaining = (ScaleSimulated - ScaleDrawn).Y / ServerNudgeScale.Y;
		return TestTrue(FString::Printf(TEXT("Fixture setup: the parent is still drawn between the scale it had, %s, and the scale it is simulated at, %s, at least half of the change back, the offset halving every %.0f s; it is drawn at %s"),
			*ScaleBefore.ToString(), *ScaleSimulated.ToString(), SlowHalfLifeSeconds, *ScaleDrawn.ToString()),
			Remaining >= 0.5 && Remaining <= 1.0 + DrawnTolerance && FMath::IsNearlyEqual(ScaleDrawn.X, ScaleSimulated.X, DrawnTolerance) && FMath::IsNearlyEqual(ScaleDrawn.Z, ScaleSimulated.Z, DrawnTolerance));
	}

	// From now on every tick of the client world records where the child is drawn at its PostPhysics phase.
	// False, the error added, when the client world has no such phase to record at.
	bool RecordChildDrawnInTick()
	{
		UWorldExecutionSubsystem* Execution = Fixture.ClientContext.World->GetSubsystem<UWorldExecutionSubsystem>();
		IExecutionPhase* PostPhysics = Execution != nullptr ? Execution->GetPostPhysics() : nullptr;
		if (!TestNotNull(TEXT("Fixture setup: the client world has a PostPhysics execution phase"), PostPhysics))
		{
			return false;
		}
		ChildDrawnInTickRecorder = PostPhysics->RegisterFunction(TEXT("RenderSmoothingDependentTests.ChildDrawnInTick"), [this](float)
		{
			ChildDrawnInTick = Drawn(ClientChildTransform).GetLocation();
		});
		return true;
	}

	// Ticks until a frame in which the client world ticked has ended: what a tick places can then be compared with where things are drawn.
	bool TickUntilClientWorldTicked()
	{
		ChildDrawnInTick.Reset();
		return TickUntilWithin([this]() { return ChildDrawnInTick.IsSet(); }, MaxSetupSeconds);
	}

	// The server gives ServerEntity the probe's mesh, which replicates.
	// On the client, the mesh gives the entity the Mass entity that carries its render offset.
	// False, the error added, when the client's mesh did not reach its world.
	bool GiveMeshOnTheClient(verse::entity* ServerEntity, verse::transform_component* ClientTransform)
	{
		CallOn(Fixture.ServerContext.World, [this, ServerEntity]()
		{
			ServerProbe->GiveMesh(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerEntity));
		});
		verse::entity* ClientEntity = ClientTransform->GetEntity();
		const bool bInWorld = TickUntilWithin([ClientEntity]()
		{
			verse::mesh_component* ClientMesh = ClientEntity->GetComponentByType<verse::mesh_component>();
			FMeshEntityComponentBaseImpl* ClientImpl = ClientMesh != nullptr ? ClientMesh->GetImplementationAs<FMeshEntityComponentBaseImpl>() : nullptr;
			return ClientImpl != nullptr && ClientImpl->IsAddedToWorld();
		}, MaxSetupSeconds);
		return TestTrue(FString::Printf(TEXT("Fixture setup: the mesh replicated to the client and is in its world within %.0f s"), MaxSetupSeconds), bInWorld);
	}

	void TearDownDependentWorlds()
	{
		if (ChildDrawnInTickRecorder.IsConnected())
		{
			FExecutionManager::Get().Unregister(ChildDrawnInTickRecorder);
		}
		ChildDrawnInTick.Reset();
		ServerDependentEntity = nullptr;
		ClientDependentTransform = nullptr;
		TearDownWorlds();
	}

END_DEFINE_CADENCE_SPEC(FRenderSmoothingDependentTests)

void FRenderSmoothingDependentTests::Define()
{
	AfterEach([this]()
	{
		TearDownDependentWorlds();
	});

	DefineForEachCadenceMode([this]()
	{
		// Nothing tracks the child, so nothing corrects it and it has no offset of its own: it is drawn with its parent's.
		It("untracked child drawn with parent", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			if (!TestFalse(TEXT("Fixture setup: the client does not track the child"), IsTrackedOnClient(ClientChildTransform)) || !MoveServerParentUntilDrawnAway())
			{
				return;
			}
			const FVector ParentOffset = DrawnOffset(ClientParentTransform);
			const FVector ChildOffset = DrawnOffset(ClientChildTransform);

			TestTrue(FString::Printf(TEXT("the child is drawn as far from where it is simulated as its parent is, %s, within %.2f units; got %s"), *ParentOffset.ToString(), DrawnTolerance, *ChildOffset.ToString()),
				ChildOffset.Equals(ParentOffset, DrawnTolerance));
		});

		// A tracked child is corrected with its parent, and its global jumps as far as the parent's does.
		// Its source measures its local transform, which the correction did not move, so the parent's offset reaches it once.
		It("tracked child offset once", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ true))
			{
				return;
			}
			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			if (!TestTrue(TEXT("Fixture setup: the client tracks the child"), IsTrackedOnClient(ClientChildTransform)) || !MoveServerParentUntilDrawnAway())
			{
				return;
			}
			const FVector ParentOffset = DrawnOffset(ClientParentTransform);
			const FVector ChildOffset = DrawnOffset(ClientChildTransform);

			TestFalse(TEXT("the correction left the child no offset of its own, its local transform not having moved"), ShowsOffset(ClientChildTransform));
			TestTrue(FString::Printf(TEXT("the child is drawn as far from where it is simulated as its parent is, %s, and not twice as far, within %.2f units; got %s"), *ParentOffset.ToString(), DrawnTolerance, *ChildOffset.ToString()),
				ChildOffset.Equals(ParentOffset, DrawnTolerance));
		});

		// A tracked child that is corrected itself, under a parent turned a quarter round.
		// The offset its source measures is in its parent's space, along axes that are not the world's.
		// Where the child is drawn takes that offset into the world through the parent.
		It("own offset follows parent space", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ true))
			{
				return;
			}
			verse::predicts_transform_probe* ServerChildProbe = ServerChildEntity->GetComponentByType<verse::predicts_transform_probe>();
			verse::transform_component* ServerChildTransform = ServerChildEntity->GetComponentByType<verse::transform_component>();
			verse::transform_component* ServerParentTransform = ServerParentEntity->GetComponentByType<verse::transform_component>();
			const verse::predicts_transform_probe* ClientChildProbe = ClientChildTransform->GetEntity()->GetComponentByType<verse::predicts_transform_probe>();
			ENTITY_TEST_NOT_NULL(TEXT("Fixture setup: the server child's probe"), ServerChildProbe);
			ENTITY_TEST_NOT_NULL(TEXT("Fixture setup: the server child's transform"), ServerChildTransform);
			ENTITY_TEST_NOT_NULL(TEXT("Fixture setup: the server parent's transform"), ServerParentTransform);
			ENTITY_TEST_NOT_NULL(TEXT("Fixture setup: the client child's probe"), ClientChildProbe);

			// The child becomes a predicted mover too, so that a replay is what corrects it.
			CallOn(Fixture.ServerContext.World, [ServerChildProbe]() { ServerChildProbe->SetMovesSelf(verse::FExecutionContext::GetActiveContext(), true); });
			const bool bChildMoves = TickUntilWithin([ClientChildProbe]() { return ClientChildProbe->CountAccesses(EPredictedTransformTarget::SelfWrite, /*bResimulating*/ false) > 0; }, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client moves the child from its <predicts> handler within %.0f s"), MaxSetupSeconds), bChildMoves))
			{
				return;
			}

			// The parent stops, and the server then turns it a quarter round, with no render smoothing yet: the turn is to leave no offset.
			StopMover(ServerProbe);
			const FQuat QuarterTurn(FVector::UpVector, UE_HALF_PI);
			FTransform Turned = ServerParentTransform->GetLocalFTransform();
			Turned.SetRotation(QuarterTurn);
			ServerParentTransform->SetLocalFTransform(Turned);
			const bool bParentTurned = TickUntilWithin([this, &QuarterTurn]() { return Simulated(ClientParentTransform).GetRotation().AngularDistance(QuarterTurn) <= UE_KINDA_SMALL_NUMBER; }, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client's parent is turned a quarter round within %.0f s of the server turning it; it is at %s"), MaxSetupSeconds, *Simulated(ClientParentTransform).GetRotation().Rotator().ToString()), bParentTurned))
			{
				return;
			}

			// The child stops in its turn, its last predicted write still in the ring when the server moves it by itself.
			StopMover(ServerChildProbe);
			StartSmoothing(SlowHalfLifeSeconds);

			// The server moves the idle child along its parent's forward and rolls it about that axis.
			// Nothing predicted on the client knows of that move.
			const double NudgeAngle = FMath::DegreesToRadians(ServerNudgeYawDegrees);
			const FTransform ChildBefore = Simulated(ClientChildTransform);
			FTransform Moved = ServerChildTransform->GetLocalFTransform();
			Moved.AddToTranslation(FVector(ServerNudgeX, 0.0, 0.0));
			Moved.SetRotation((FQuat(FVector::ForwardVector, NudgeAngle) * Moved.GetRotation()).GetNormalized());
			ServerChildTransform->SetLocalFTransform(Moved);
			const bool bShows = TickUntilWithin([this]() { return ShowsOffset(ClientChildTransform); }, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: render smoothing shows an offset over the client's child, and none over its parent, within %.0f s of the server moving the child by itself\n%s"), MaxSetupSeconds, *ClientProbe->Dump()),
				bShows && !ShowsOffset(ClientParentTransform)))
			{
				return;
			}
			const FTransform ChildSimulated = Simulated(ClientChildTransform);
			const double MovedBy = FVector::Dist(ChildSimulated.GetLocation(), ChildBefore.GetLocation());
			const double TurnedBy = ChildSimulated.GetRotation().AngularDistance(ChildBefore.GetRotation());
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the replay moved the child by at least half of the server's %.0f units and turned it by at least half of the server's %.0f degrees; it moved %.1f units and turned %.1f degrees"),
				ServerNudgeX, ServerNudgeYawDegrees, MovedBy, FMath::RadiansToDegrees(TurnedBy)), MovedBy >= ServerNudgeX / 2.0 && TurnedBy >= NudgeAngle / 2.0))
			{
				return;
			}
			const FTransform ChildDrawn = Drawn(ClientChildTransform);
			const double DrawnFromBefore = FVector::Dist(ChildDrawn.GetLocation(), ChildBefore.GetLocation());
			const double DrawnTurnFromBefore = ChildDrawn.GetRotation().AngularDistance(ChildBefore.GetRotation());

			TestTrue(FString::Printf(TEXT("the child is still drawn within a quarter of the server's %.0f units of where it was before the replay moved it, %s, the offset halving every %.0f s; it is drawn at %s, %.1f units from there"),
				ServerNudgeX, *ChildBefore.GetLocation().ToString(), SlowHalfLifeSeconds, *ChildDrawn.GetLocation().ToString(), DrawnFromBefore), DrawnFromBefore <= ServerNudgeX / 4.0);
			TestTrue(FString::Printf(TEXT("the child is still drawn turned within a quarter of the server's %.0f degrees of how it was before the replay turned it, %s; it is drawn at %s, %.1f degrees from there"),
				ServerNudgeYawDegrees, *ChildBefore.GetRotation().Rotator().ToString(), *ChildDrawn.GetRotation().Rotator().ToString(), FMath::RadiansToDegrees(DrawnTurnFromBefore)), DrawnTurnFromBefore <= NudgeAngle / 4.0);
		});

		// What an entity's global follows is its origin when it has one, not its parent.
		It("origin dependent drawn with origin", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false) || !AddOriginDependent())
			{
				return;
			}
			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			if (!TestFalse(TEXT("Fixture setup: the client does not track the dependent"), IsTrackedOnClient(ClientDependentTransform)) || !MoveServerParentUntilDrawnAway())
			{
				return;
			}
			const FVector ParentOffset = DrawnOffset(ClientParentTransform);
			const FVector DependentOffset = DrawnOffset(ClientDependentTransform);

			TestTrue(FString::Printf(TEXT("the dependent is drawn as far from where it is simulated as the parent it has as its origin is, %s, within %.2f units; got %s")
				, *ParentOffset.ToString(), DrawnTolerance, *DependentOffset.ToString()), DependentOffset.Equals(ParentOffset, DrawnTolerance));
		});

		// A parent drawn turned back from where it is simulated carries its child round with it.
		// The child keeps its place and its facing under the parent as the parent is drawn.
		It("rotation turns child about parent", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			const double NudgeYaw = FMath::DegreesToRadians(ServerNudgeYawDegrees);
			if (!MoveServerParentUntilOffsetShows(FVector::ZeroVector, FQuat(FVector::UpVector, NudgeYaw)))
			{
				return;
			}
			const FTransform ParentDrawn = Drawn(ClientParentTransform);
			const double ParentTurnedBack = ParentDrawn.GetRotation().AngularDistance(Simulated(ClientParentTransform).GetRotation());
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the parent is still drawn turned back by at least half of the server's %.0f-degree turn, the offset halving every %.0f s; it is drawn %.1f degrees back"),
				ServerNudgeYawDegrees, SlowHalfLifeSeconds, FMath::RadiansToDegrees(ParentTurnedBack)), ParentTurnedBack >= NudgeYaw / 2.0))
			{
				return;
			}
			const FTransform ChildDrawn = Drawn(ClientChildTransform);
			const FVector ChildUnderDrawnParent = ParentDrawn.TransformPosition(ChildLocalOffset);

			TestTrue(FString::Printf(TEXT("the child is drawn at its place under the parent as the parent is drawn, %s, within %.2f units; got %s, with %s where it is simulated"),
				*ChildUnderDrawnParent.ToString(), DrawnTolerance, *ChildDrawn.GetLocation().ToString(), *Simulated(ClientChildTransform).GetLocation().ToString()),
				ChildDrawn.GetLocation().Equals(ChildUnderDrawnParent, DrawnTolerance));
			TestTrue(FString::Printf(TEXT("the child is drawn turned as its parent is drawn, %s; got %s"), *ParentDrawn.GetRotation().Rotator().ToString(), *ChildDrawn.GetRotation().Rotator().ToString()),
				ChildDrawn.GetRotation().AngularDistance(ParentDrawn.GetRotation()) <= UE_KINDA_SMALL_NUMBER);

			// What is read is what remains of the turn, not the turn the correction made.
			TickForSeconds(SlowFadeWatchSeconds);
			const double ParentTurnedBackLater = Drawn(ClientParentTransform).GetRotation().AngularDistance(Simulated(ClientParentTransform).GetRotation());
			TestTrue(FString::Printf(TEXT("%.2f s later the parent is drawn turned back by less, the turn fading: %.2f degrees then, %.2f degrees now"),
				SlowFadeWatchSeconds, FMath::RadiansToDegrees(ParentTurnedBack), FMath::RadiansToDegrees(ParentTurnedBackLater)), ParentTurnedBackLater < ParentTurnedBack);
		});

		/** A parent drawn at the scale it had before the server scaled it keeps its child at the child's place and scale under that drawn scale, and the scale fades as a position does. */
		It("scale stretches child about parent", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			if (!ScaleServerParentUntilDrawnBack())
			{
				return;
			}
			const FTransform ParentDrawn = Drawn(ClientParentTransform);
			const double DrawnBack = (Simulated(ClientParentTransform).GetScale3D() - ParentDrawn.GetScale3D()).Y;
			const FTransform ChildDrawn = Drawn(ClientChildTransform);
			const FVector ChildUnderDrawnParent = ParentDrawn.TransformPosition(ChildLocalOffset);

			TestTrue(FString::Printf(TEXT("the child is drawn at its place under the parent as the parent is drawn, %s, within %.2f units; got %s, with %s where it is simulated"),
				*ChildUnderDrawnParent.ToString(), DrawnTolerance, *ChildDrawn.GetLocation().ToString(), *Simulated(ClientChildTransform).GetLocation().ToString()),
				ChildDrawn.GetLocation().Equals(ChildUnderDrawnParent, DrawnTolerance));
			TestTrue(FString::Printf(TEXT("the child is drawn at the scale its parent is drawn at, %s, within %.2f; got %s"), *ParentDrawn.GetScale3D().ToString(), DrawnTolerance, *ChildDrawn.GetScale3D().ToString()),
				ChildDrawn.GetScale3D().Equals(ParentDrawn.GetScale3D(), DrawnTolerance));

			TickForSeconds(SlowFadeWatchSeconds);
			const double DrawnBackLater = (Simulated(ClientParentTransform).GetScale3D() - Drawn(ClientParentTransform).GetScale3D()).Y;
			TestTrue(FString::Printf(TEXT("%.2f s later the parent is drawn nearer the scale it is simulated at and not past it, the scale fading: %.3f back then, %.3f now"), SlowFadeWatchSeconds, DrawnBack, DrawnBackLater),
				DrawnBackLater < DrawnBack && DrawnBackLater >= 0.0);
		});

		/** The render offset carries the scale, so Mass presents an entity at the scale it is drawn at. */
		It("mass draws parent and child scale", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			if (!GiveMeshOnTheClient(ServerParentEntity, ClientParentTransform) || !GiveMeshOnTheClient(ServerChildEntity, ClientChildTransform))
			{
				return;
			}
			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			if (!RecordChildDrawnInTick() || !ScaleServerParentUntilDrawnBack())
			{
				return;
			}
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client world ticked within %.0f s"), MaxSetupSeconds), TickUntilClientWorldTicked()))
			{
				return;
			}
			// The transform publication stages the offset at the end of the frame, a phase this fixture's ticks do not reach.
			Fixture.ClientContext.World->SendAllEndOfFrameUpdates();
			for (const verse::transform_component* ClientTransform : { ClientParentTransform, ClientChildTransform })
			{
				const TCHAR* Who = (ClientTransform == ClientParentTransform) ? TEXT("parent") : TEXT("child");
				const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(ClientTransform->GetEntity());
				if (!TestTrue(FString::Printf(TEXT("the client's %s has a Mass entity that carries a render offset"), Who)
					, View.IsValid() && View.GetFragmentDataPtr<FMassRenderOffsetFragment>() != nullptr))
				{
					continue;
				}
				const FTransform MassDrawn = UE::MassEngine::RenderPose::GetRenderTransform(View);
				const FTransform EntityDrawn = Drawn(ClientTransform);
				TestTrue(FString::Printf(TEXT("Mass draws the %s where and at the scale it is drawn, %s, within %.2f; it draws it at %s, with %s where it is simulated"),
					Who, *EntityDrawn.ToHumanReadableString(), DrawnTolerance, *MassDrawn.ToHumanReadableString(), *Simulated(ClientTransform).ToHumanReadableString()),
					MassDrawn.Equals(EntityDrawn, DrawnTolerance) && !EntityDrawn.GetScale3D().Equals(Simulated(ClientTransform).GetScale3D(), DrawnTolerance));
			}
		});

		// The parent and the child are at rest once the replay moved them, and the offset goes on fading well after that.
		// What draws the child hears of it through the child's transform changed connector in every frame the drawn pose changes.
		// It hears nothing more once the offset has faded.
		It("fade signals child at rest", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			StopMover(ServerProbe);
			StartSmoothing(FadeHalfLifeSeconds);
			// Asked for before the move, so the graph has placed the connector by the time the fade is watched.
			const FUpdateConnector& ChildChanged = ClientChildTransform->GetTransformChangedConnector();
			if (!MoveServerParentUntilOffsetShows(FVector(ServerNudgeX, 0.0, 0.0), FQuat::Identity))
			{
				return;
			}

			uint64 Serial = FExecutionManager::Get().GetSignalSerial(ChildChanged);
			FTransform ChildDrawn = Drawn(ClientChildTransform);
			int32 Frames = 0;
			int32 SignaledFrames = 0;
			int32 RedrawnFrames = 0;
			auto&& CountFrame = [this, &ChildChanged, &Serial, &ChildDrawn, &Frames, &SignaledFrames, &RedrawnFrames]()
			{
				const uint64 SerialNow = FExecutionManager::Get().GetSignalSerial(ChildChanged);
				const FTransform ChildDrawnNow = Drawn(ClientChildTransform);
				++Frames;
				SignaledFrames += (SerialNow != Serial) ? 1 : 0;
				RedrawnFrames += ChildDrawnNow.Equals(ChildDrawn, 0.0) ? 0 : 1;
				Serial = SerialNow;
				ChildDrawn = ChildDrawnNow;
			};

			const double FadeBegan = ServerSeconds();
			const bool bFaded = TickUntilWithin([this]() { return !ShowsOffset(ClientParentTransform); }, MaxFadeSeconds, CountFrame);
			const double FadeSeconds = ServerSeconds() - FadeBegan;
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the parent's offset faded out within %.0f s, and was watched for at least its half-life of %.2f s; watched for %.2f s"), MaxFadeSeconds, FadeHalfLifeSeconds, FadeSeconds),
				bFaded && FadeSeconds >= FadeHalfLifeSeconds))
			{
				return;
			}
			TestEqual(FString::Printf(TEXT("the child's transform changed connector was signaled in every one of the %d frames the parent's offset faded over, %.2f s with nothing simulated moving; signaled in %d"), Frames, FadeSeconds, SignaledFrames),
				SignaledFrames, Frames);
			TestEqual(FString::Printf(TEXT("where the child is drawn changed in every one of those %d frames; changed in %d"), Frames, RedrawnFrames), RedrawnFrames, Frames);

			Frames = 0;
			SignaledFrames = 0;
			TickForSeconds(RestSeconds, CountFrame);
			TestEqual(FString::Printf(TEXT("nothing signals the child's transform changed connector in the %.2f s after the fade; signaled in %d of %d frames"), RestSeconds, SignaledFrames, Frames), SignaledFrames, 0);
		});

		// What a frame places while the world ticks, a camera or a sound, reads the offset the frame ends with, the one a mesh is drawn from.
		// A function at the client world's PostPhysics phase, where a camera director evaluates, records where the child is drawn.
		// In every frame of the fade that is where the child is still drawn once the frame has ended.
		It("drawn pose steady within a frame", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			if (!RecordChildDrawnInTick() || !MoveServerParentUntilDrawnAway())
			{
				return;
			}

			int32 TickedFrames = 0;
			double LargestStepWithinFrame = 0.0;
			double LargestStepBetweenFrames = 0.0;
			FVector ChildDrawn = Drawn(ClientChildTransform).GetLocation();
			ChildDrawnInTick.Reset();
			TickForSeconds(SlowFadeWatchSeconds, [this, &TickedFrames, &LargestStepWithinFrame, &LargestStepBetweenFrames, &ChildDrawn]()
			{
				const FVector ChildDrawnNow = Drawn(ClientChildTransform).GetLocation();
				// A frame whose world did not tick placed nothing.
				if (ChildDrawnInTick.IsSet())
				{
					++TickedFrames;
					LargestStepWithinFrame = FMath::Max(LargestStepWithinFrame, FVector::Dist(ChildDrawnInTick.GetValue(), ChildDrawnNow));
					ChildDrawnInTick.Reset();
				}
				LargestStepBetweenFrames = FMath::Max(LargestStepBetweenFrames, FVector::Dist(ChildDrawn, ChildDrawnNow));
				ChildDrawn = ChildDrawnNow;
			});

			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client world ticked in more than one frame of the %.2f s watched, and the fade moved where the child is drawn by well over %.2f units from one frame to the next; %d frames, %.3f units"),
				SlowFadeWatchSeconds, DrawnTolerance, TickedFrames, LargestStepBetweenFrames), TickedFrames > 1 && LargestStepBetweenFrames > 10.0 * DrawnTolerance))
			{
				return;
			}
			TestTrue(FString::Printf(TEXT("in each of the %d frames the client world ticked, the child was drawn at the PostPhysics phase where it was still drawn once the frame had ended, within %.2f units; the largest difference was %.3f units, against %.3f units between two frames"),
				TickedFrames, DrawnTolerance, LargestStepWithinFrame, LargestStepBetweenFrames), LargestStepWithinFrame <= DrawnTolerance);
		});

		// A sound is heard where its entity is drawn.
		// Nothing tracks the child, so that is where its parent's offset draws it.
		// Nothing plays the sound, so only the transform's signal moves its audio component.
		// The offsets age before the world ticks, so the tick that consumes that signal places the sound with the offset the frame ends with.
		// A sound presented through Mass has its own spec below, so this one asks for the audio component.
		It("sound heard where drawn", [this]()
		{
			// Without sound a sound_component presents nothing to place.
			if (!GEngine->UseSound())
			{
				AddInfo(TEXT("skipped: this run has no sound, so a sound presents nothing to place"));
				return;
			}
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			if (!PresentSoundsThroughAudioComponents())
			{
				return;
			}
			CallOn(Fixture.ServerContext.World, [this]()
			{
				ServerProbe->GiveSound(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerChildEntity));
			});
			const verse::entity* ClientChildEntity = ClientChildTransform->GetEntity();
			TickUntilWithin([ClientChildEntity]() { return ClientChildEntity->GetComponentByType<verse::sound_component>() != nullptr; }, MaxSetupSeconds);
			const verse::sound_component* ClientSound = ClientChildEntity->GetComponentByType<verse::sound_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Fixture setup: the sound replicated to the client's child"), ClientSound);
			const UAudioComponent* ClientAudio = ClientSound->GetAudioComponent();
			ENTITY_TEST_NOT_NULL(TEXT("Fixture setup: the client's sound has an audio component to place"), ClientAudio);

			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			if (!RecordChildDrawnInTick() || !MoveServerParentUntilDrawnAway())
			{
				return;
			}
			// In the frame the correction lands the child is drawn where it was, which is where the sound already is.
			// Read once the offset has faded some, at the end of a frame whose world ticked: a frame that only renders places nothing.
			TickForSeconds(SlowFadeWatchSeconds);
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client world ticked within %.0f s"), MaxSetupSeconds), TickUntilClientWorldTicked()))
			{
				return;
			}
			const FVector HeardAt = ClientAudio->GetComponentLocation();
			const FVector DrawnAt = Drawn(ClientChildTransform).GetLocation();
			const FVector SimulatedAt = Simulated(ClientChildTransform).GetLocation();
			const double DrawnAway = FVector::Dist(DrawnAt, SimulatedAt);
			const double HeardAway = FVector::Dist(HeardAt, DrawnAt);

			TestTrue(FString::Printf(TEXT("the sound is heard where its entity is drawn, %s, within %.2f units, with %.1f units between there and where the entity is simulated, %s; it is heard at %s, %.3f units from where the entity is drawn"),
				*DrawnAt.ToString(), DrawnTolerance, DrawnAway, *SimulatedAt.ToString(), *HeardAt.ToString(), HeardAway), HeardAway <= DrawnTolerance);
		});

		// A Mass entity carries where it is drawn in its own fragments.
		// The corrected parent and the child that follows it each carry a render offset on their Mass entity.
		// Nothing tracks the child, so the offset staged for it is its parent's.
		It("mass draws parent and child offset", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			if (!GiveMeshOnTheClient(ServerParentEntity, ClientParentTransform) || !GiveMeshOnTheClient(ServerChildEntity, ClientChildTransform))
			{
				return;
			}
			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			if (!RecordChildDrawnInTick() || !MoveServerParentUntilDrawnAway())
			{
				return;
			}
			// Read once the offset has faded some, after a frame whose world ticked.
			TickForSeconds(SlowFadeWatchSeconds);
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client world ticked within %.0f s"), MaxSetupSeconds), TickUntilClientWorldTicked()))
			{
				return;
			}
			// The transform publication stages the offset at the end of the frame, a phase this fixture's ticks do not reach.
			Fixture.ClientContext.World->SendAllEndOfFrameUpdates();
			const FMassEntityView ParentView = UE::SceneGraphAPI::Mass::GetEntityView(ClientParentTransform->GetEntity());
			const FMassEntityView ChildView = UE::SceneGraphAPI::Mass::GetEntityView(ClientChildTransform->GetEntity());
			if (!TestTrue(TEXT("Fixture setup: the client's parent and child each have a Mass entity"), ParentView.IsValid() && ChildView.IsValid()))
			{
				return;
			}
			const FVector ParentOffset = DrawnOffset(ClientParentTransform);
			const FVector ChildOffset = DrawnOffset(ClientChildTransform);
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the parent is still drawn at least a quarter of the server's %.0f-unit move away from where it is simulated; it is drawn %.1f units away"), ServerNudgeX, ParentOffset.Size()),
				ParentOffset.Size() >= ServerNudgeX / 4.0))
			{
				return;
			}
			const FMassRenderOffsetFragment* ParentFragment = ParentView.GetFragmentDataPtr<FMassRenderOffsetFragment>();
			const FMassRenderOffsetFragment* ChildFragment = ChildView.GetFragmentDataPtr<FMassRenderOffsetFragment>();
			const FVector ParentStaged = ParentFragment != nullptr ? ParentFragment->Translation : FVector::ZeroVector;
			const FVector ChildStaged = ChildFragment != nullptr ? ChildFragment->Translation : FVector::ZeroVector;

			TestTrue(FString::Printf(TEXT("Mass draws the parent as far from where it is simulated as it is drawn, %s, within %.2f units; the offset it holds is %s"), *ParentOffset.ToString(), DrawnTolerance, *ParentStaged.ToString()),
				ParentStaged.Equals(ParentOffset, DrawnTolerance));
			TestTrue(FString::Printf(TEXT("Mass draws the child as far from where it is simulated as it is drawn, %s, within %.2f units; the offset it holds is %s"), *ChildOffset.ToString(), DrawnTolerance, *ChildStaged.ToString()),
				ChildStaged.Equals(ChildOffset, DrawnTolerance));
		});

		// A correction moves where the parent is simulated and starts its offset in the same replay.
		// Mass gets neither before the frame ends, and both in the one pass that ends it: the parent never shows at the corrected pose with no offset.
		It("mass gets correction and offset in one pass", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			if (!GiveMeshOnTheClient(ServerParentEntity, ClientParentTransform))
			{
				return;
			}
			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			Fixture.ClientContext.World->SendAllEndOfFrameUpdates();
			const FMassEntityView RestedView = UE::SceneGraphAPI::Mass::GetEntityView(ClientParentTransform->GetEntity());
			if (!TestTrue(TEXT("Fixture setup: the client's parent has a Mass entity that carries no render offset at rest")
				, RestedView.IsValid() && RestedView.GetFragmentDataPtr<FMassRenderOffsetFragment>() == nullptr))
			{
				return;
			}
			const FVector RestedAt = UE::MassEngine::RenderPose::GetRenderTransform(RestedView).GetLocation();
			if (!MoveServerParentUntilDrawnAway())
			{
				return;
			}
			const FVector SimulatedAt = Simulated(ClientParentTransform).GetLocation();
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the replay moved the parent at least half of the server's %.0f-unit move from %s; it is simulated at %s")
				, ServerNudgeX, *RestedAt.ToString(), *SimulatedAt.ToString()), FVector::Dist(SimulatedAt, RestedAt) >= ServerNudgeX / 2.0))
			{
				return;
			}

			// The replay ran inside this fixture's ticks, which reach no end of frame.
			const FMassEntityView HeldView = UE::SceneGraphAPI::Mass::GetEntityView(ClientParentTransform->GetEntity());
			const FVector HeldAt = UE::MassEngine::RenderPose::GetRenderTransform(HeldView).GetLocation();
			TestNull(TEXT("the parent's entity carries no render offset before the frame of the correction ends"), HeldView.GetFragmentDataPtr<FMassRenderOffsetFragment>());
			TestTrue(FString::Printf(TEXT("Mass still draws the parent where it did before the correction, %s, within %.2f units, until the frame ends; it draws it at %s")
				, *RestedAt.ToString(), DrawnTolerance, *HeldAt.ToString()), HeldAt.Equals(RestedAt, DrawnTolerance));

			Fixture.ClientContext.World->SendAllEndOfFrameUpdates();
			// Staging the offset moved the entity to another archetype, so the view is taken again.
			const FMassEntityView CorrectedView = UE::SceneGraphAPI::Mass::GetEntityView(ClientParentTransform->GetEntity());
			const FVector MassSimulatedAt = CorrectedView.GetFragmentData<FTransformFragment>().GetTransform().GetLocation();
			const FVector MassDrawnAt = UE::MassEngine::RenderPose::GetRenderTransform(CorrectedView).GetLocation();
			const FVector DrawnAt = Drawn(ClientParentTransform).GetLocation();
			TestTrue(FString::Printf(TEXT("one end-of-frame pass gives Mass where the parent is simulated, %s, within %.2f units; Mass has it at %s")
				, *SimulatedAt.ToString(), DrawnTolerance, *MassSimulatedAt.ToString()), MassSimulatedAt.Equals(SimulatedAt, DrawnTolerance));
			TestNotNull(TEXT("the same pass gives the parent's entity its render offset"), CorrectedView.GetFragmentDataPtr<FMassRenderOffsetFragment>());
			TestTrue(FString::Printf(TEXT("after that pass Mass draws the parent where it is drawn, %s, within %.2f units; it draws it at %s")
				, *DrawnAt.ToString(), DrawnTolerance, *MassDrawnAt.ToString()), MassDrawnAt.Equals(DrawnAt, DrawnTolerance));
		});

		// Mass places a sound from its own fragments, so the sound follows the fade through the render offset its entity carries.
		// The sound's entity is the corrected parent's child, so the offset staged for it is its parent's.
		// Mass audio stays on, which a game world presents sounds through by default.
		It("mass sound on the child follows the fade", [this]()
		{
			if (!GEngine->UseSound())
			{
				AddInfo(TEXT("skipped: this run has no sound, so a sound presents nothing"));
				return;
			}
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			CallOn(Fixture.ServerContext.World, [this]()
			{
				ServerProbe->GiveSound(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerChildEntity));
			});
			const verse::entity* ClientChildEntity = ClientChildTransform->GetEntity();
			TickUntilWithin([ClientChildEntity]() { return ClientChildEntity->GetComponentByType<verse::sound_component>() != nullptr; }, MaxSetupSeconds);
			if (!TestNotNull(TEXT("Fixture setup: the sound replicated to the client's child"), ClientChildEntity->GetComponentByType<verse::sound_component>()))
			{
				return;
			}
			const FMassEntityView ChildView = UE::SceneGraphAPI::Mass::GetEntityView(ClientChildTransform->GetEntity());
			if (!TestTrue(TEXT("Fixture setup: the client's child has a Mass entity"), ChildView.IsValid()))
			{
				return;
			}
			if (!TestNotNull(TEXT("the client's sound is presented through Mass"), ChildView.GetFragmentDataPtr<FMassActiveSoundFragment>()))
			{
				return;
			}

			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			if (!RecordChildDrawnInTick() || !MoveServerParentUntilDrawnAway())
			{
				return;
			}
			TickForSeconds(SlowFadeWatchSeconds);
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client world ticked within %.0f s"), MaxSetupSeconds), TickUntilClientWorldTicked()))
			{
				return;
			}
			// The transform publication stages the offset at the end of the frame, a phase this fixture's ticks do not reach.
			Fixture.ClientContext.World->SendAllEndOfFrameUpdates();
			const FVector DrawnAt = Drawn(ClientChildTransform).GetLocation();
			const FVector SimulatedAt = Simulated(ClientChildTransform).GetLocation();
			// Staging the offset moved the entity to another archetype, so the view is taken again.
			const FMassEntityView FadingView = UE::SceneGraphAPI::Mass::GetEntityView(ClientChildTransform->GetEntity());
			const FVector PlacedAt = UE::MassEngine::RenderPose::GetRenderTransform(FadingView).GetLocation();
			TestNotNull(TEXT("the sound's entity carries a render offset while its parent is drawn away"), FadingView.GetFragmentDataPtr<FMassRenderOffsetFragment>());
			TestTrue(FString::Printf(TEXT("Mass places the sound where its entity is drawn, %s, within %.2f units; it places it at %s")
				, *DrawnAt.ToString(), DrawnTolerance, *PlacedAt.ToString()), PlacedAt.Equals(DrawnAt, DrawnTolerance));
			TestFalse(FString::Printf(TEXT("the sound is placed away from where its entity is simulated, %s"), *SimulatedAt.ToString())
				, PlacedAt.Equals(SimulatedAt, DrawnTolerance));

			// The fade ends: the offset is taken back, and the sound is placed where its entity is simulated.
			StartSmoothing(FadeHalfLifeSeconds);
			const bool bFaded = TickUntilWithin([this]() { return !ShowsOffset(ClientParentTransform); }, MaxFadeSeconds);
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the parent's offset faded out within %.0f s"), MaxFadeSeconds), bFaded))
			{
				return;
			}
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client world ticked within %.0f s"), MaxSetupSeconds), TickUntilClientWorldTicked()))
			{
				return;
			}
			Fixture.ClientContext.World->SendAllEndOfFrameUpdates();
			const FMassEntityView RestedView = UE::SceneGraphAPI::Mass::GetEntityView(ClientChildTransform->GetEntity());
			const FVector PlacedAfterAt = UE::MassEngine::RenderPose::GetRenderTransform(RestedView).GetLocation();
			const FVector SimulatedAfterAt = Simulated(ClientChildTransform).GetLocation();
			TestNull(TEXT("the sound's entity carries no render offset once the fade is over"), RestedView.GetFragmentDataPtr<FMassRenderOffsetFragment>());
			TestTrue(FString::Printf(TEXT("Mass places the sound where its entity is simulated, %s, within %.2f units, once the fade is over; it places it at %s")
				, *SimulatedAfterAt.ToString(), DrawnTolerance, *PlacedAfterAt.ToString()), PlacedAfterAt.Equals(SimulatedAfterAt, DrawnTolerance));
		});

		// Mass places a light from its own fragments, so the light follows the fade through the render offset its entity carries.
		// The light's entity is the corrected parent's child, so the offset staged for it is its parent's.
		It("mass light on the child follows the fade", [this]()
		{
			if (!SetUpWorlds(/*bProbeOnChild*/ false))
			{
				return;
			}
			if (!PresentLightsThroughMass())
			{
				return;
			}
			CallOn(Fixture.ServerContext.World, [this]()
			{
				ServerProbe->GiveLight(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerChildEntity));
			});
			const verse::entity* ClientChildEntity = ClientChildTransform->GetEntity();
			TickUntilWithin([ClientChildEntity]() { return ClientChildEntity->GetComponentByType<verse::sphere_light_component>() != nullptr; }, MaxSetupSeconds);
			if (!TestNotNull(TEXT("Fixture setup: the light replicated to the client's child"), ClientChildEntity->GetComponentByType<verse::sphere_light_component>()))
			{
				return;
			}
			const FMassEntityView ChildView = UE::SceneGraphAPI::Mass::GetEntityView(ClientChildTransform->GetEntity());
			if (!TestTrue(TEXT("Fixture setup: the client's child has a Mass entity"), ChildView.IsValid()))
			{
				return;
			}
			if (!TestNotNull(TEXT("the client's light is presented through Mass"), ChildView.GetFragmentDataPtr<FMassLightFragment>()))
			{
				return;
			}

			StopMover(ServerProbe);
			StartSmoothing(SlowHalfLifeSeconds);
			if (!RecordChildDrawnInTick() || !MoveServerParentUntilDrawnAway())
			{
				return;
			}
			TickForSeconds(SlowFadeWatchSeconds);
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client world ticked within %.0f s"), MaxSetupSeconds), TickUntilClientWorldTicked()))
			{
				return;
			}
			// The transform publication stages the offset at the end of the frame, a phase this fixture's ticks do not reach.
			Fixture.ClientContext.World->SendAllEndOfFrameUpdates();
			const FVector DrawnAt = Drawn(ClientChildTransform).GetLocation();
			const FVector SimulatedAt = Simulated(ClientChildTransform).GetLocation();
			// Staging the offset moved the entity to another archetype, so the view is taken again.
			const FMassEntityView FadingView = UE::SceneGraphAPI::Mass::GetEntityView(ClientChildTransform->GetEntity());
			const FVector PlacedAt = UE::MassEngine::RenderPose::GetRenderTransform(FadingView).GetLocation();
			TestNotNull(TEXT("the light's entity carries a render offset while its parent is drawn away"), FadingView.GetFragmentDataPtr<FMassRenderOffsetFragment>());
			TestTrue(FString::Printf(TEXT("Mass places the light where its entity is drawn, %s, within %.2f units; it places it at %s")
				, *DrawnAt.ToString(), DrawnTolerance, *PlacedAt.ToString()), PlacedAt.Equals(DrawnAt, DrawnTolerance));
			TestFalse(FString::Printf(TEXT("the light is placed away from where its entity is simulated, %s"), *SimulatedAt.ToString())
				, PlacedAt.Equals(SimulatedAt, DrawnTolerance));

			// The fade ends: the offset is taken back, and the light is placed where its entity is simulated.
			StartSmoothing(FadeHalfLifeSeconds);
			const bool bFaded = TickUntilWithin([this]() { return !ShowsOffset(ClientParentTransform); }, MaxFadeSeconds);
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the parent's offset faded out within %.0f s"), MaxFadeSeconds), bFaded))
			{
				return;
			}
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client world ticked within %.0f s"), MaxSetupSeconds), TickUntilClientWorldTicked()))
			{
				return;
			}
			Fixture.ClientContext.World->SendAllEndOfFrameUpdates();
			const FMassEntityView RestedView = UE::SceneGraphAPI::Mass::GetEntityView(ClientChildTransform->GetEntity());
			const FVector PlacedAfterAt = UE::MassEngine::RenderPose::GetRenderTransform(RestedView).GetLocation();
			const FVector SimulatedAfterAt = Simulated(ClientChildTransform).GetLocation();
			TestNull(TEXT("the light's entity carries no render offset once the fade is over"), RestedView.GetFragmentDataPtr<FMassRenderOffsetFragment>());
			TestTrue(FString::Printf(TEXT("Mass places the light where its entity is simulated, %s, within %.2f units, once the fade is over; it places it at %s")
				, *SimulatedAfterAt.ToString(), DrawnTolerance, *PlacedAfterAt.ToString()), PlacedAfterAt.Equals(SimulatedAfterAt, DrawnTolerance));
		});
	});
}

// What SetUpWorlds creates besides the read targets, and how the handler writes.
enum class EProbeWorlds : uint8
{
	None = 0,
	// The write target and the unreplicated write target.
	WriteTargets = 1 << 0,
	// The target written a single time, at one heartbeat count.
	OneShotWriteTarget = 1 << 1,
	// The handler moves the write target through the probe's C++ native and the Scene Graph API, never the Verse extensions.
	NativeWrites = 1 << 2,
	// A replicated child without a transform component, for the specs whose write would give it one.
	NoTransformTarget = 1 << 3,
	// Another entity following the origin entity, for the spec whose write to it a client refuses.
	OriginWriteTarget = 1 << 4,
	// An entity at the probe's own place, an origin that moves what follows it nowhere,
	// for the specs that give the descendant parent one.
	IdentityOrigin = 1 << 5,
	// The replicated child without a transform component under the descendant parent instead of the probe's entity,
	// for the specs whose write adds it a component under an origin-based parent.
	NoTransformUnderOrigin = 1 << 6,
	// The target the handler grows through the predicted setter, its transform replication off once the client has it.
	ScaleWriteTarget = 1 << 7,
};
ENUM_CLASS_FLAGS(EProbeWorlds);

// What predicted code does to entities Cadence did not track before it touched them.
// The probe's <predicts> handler reads one target, reads another through its global under a server-moved parent,
// and moves two more at a fixed speed, one of them with its transform replication off.
// A sixth target is read only once a spec exposes it,
// in replayed runs first, so its first access happens inside a replay.
// A seventh has an origin entity, not its parent, as what its global follows,
// read only once a spec exposes it, through the Verse getter or a C++ native, a read a client refuses.
// An eighth is written a single time once a spec arms the probe.
// A ninth, created without a transform component, is written once a spec exposes it.
// A tenth follows the origin entity too and is written, never read, once a spec exposes it, a write a client refuses.
// An eleventh is grown, its scale written each run, by the specs that create it, with its transform replication off.
// The write target also serves the native write-policy specs, moved from Verse or from a C++ native.
// The descendant read target's parent serves the origin refusal specs,
// given an origin at its own place so that nothing moves.
// None of them carries a handler or a possessable, so only the predicted accesses can get them tracked.
BEGIN_DEFINE_CADENCE_SPEC(FPredictedTransformAccessTests, FTransformSpecBase, "Cadence.SceneGraph.Transform", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;

	verse::entity* ServerProbeEntity = nullptr;
	verse::predicts_transform_probe* ServerProbe = nullptr;
	verse::predicts_transform_probe* ClientProbe = nullptr;

	// The server targets: read, write, unreplicated write, the descendant read target's parent,
	// the descendant read target, the late read target, the origin read target
	// and the origin entity its global follows, and the one-shot write target.
	verse::entity* ServerRead = nullptr;
	verse::entity* ServerWrite = nullptr;
	verse::entity* ServerUnreplicatedWrite = nullptr;
	verse::entity* ServerDescendantParent = nullptr;
	verse::entity* ServerDescendant = nullptr;
	verse::entity* ServerLateRead = nullptr;
	verse::entity* ServerOriginRead = nullptr;
	verse::entity* ServerOrigin = nullptr;
	verse::entity* ServerOneShotWrite = nullptr;
	// A replicated child created without a transform component, and its client copy, for the spec that writes it.
	verse::entity* ServerNoTransform = nullptr;
	verse::entity* ClientNoTransform = nullptr;
	// The origin write target, another entity following the origin entity, for the spec that writes it.
	verse::entity* ServerOriginWrite = nullptr;
	// An entity at the probe's own place, and its client copy: the origin the refusal specs give the descendant parent.
	verse::entity* ServerIdentityOrigin = nullptr;
	verse::entity* ClientIdentityOrigin = nullptr;
	// The scale write target, which the handler grows each run, for the spec that judges its growth.
	verse::entity* ServerScaleWrite = nullptr;
	// The origin a switch test moves the origin read target to, created by the test:
	// far along X from anything the tests move, so a local read in the space of the wrong origin lands far from where the target was.
	verse::entity* ServerOtherOrigin = nullptr;
	verse::transform_component* ClientOtherOrigin = nullptr;

	// The client transform components of the same entities, the origin write target among them.
	verse::transform_component* ClientRead = nullptr;
	verse::transform_component* ClientWrite = nullptr;
	verse::transform_component* ClientUnreplicatedWrite = nullptr;
	verse::transform_component* ClientDescendantParent = nullptr;
	verse::transform_component* ClientDescendant = nullptr;
	verse::transform_component* ClientLateRead = nullptr;
	verse::transform_component* ClientOriginRead = nullptr;
	verse::transform_component* ClientOrigin = nullptr;
	verse::transform_component* ClientOneShotWrite = nullptr;
	verse::transform_component* ClientOriginWrite = nullptr;
	verse::transform_component* ClientScaleWrite = nullptr;

	static constexpr double MaxSetupSeconds = 5.0;
	// How fast a server-driven target moves along X, in units per second of the server clock.
	static constexpr double ServerSpeedX = 600.0;
	// Time a registration may take, the next tracked-object sync after the first access, plus a ring to fill behind it.
	static constexpr double RegistrationSeconds = 1.0;
	// Time a spec observes resimulations over, several late corrections' worth.
	static constexpr double ObservationSeconds = 1.5;
	// The landed history a read spec's correction reaches behind the target's newest landed state.
	static constexpr double HistorySeconds = 0.5;
	static constexpr double OtherOriginX = 5000.0;
	// Where an origin the client must not get stands along X, four times the default net cull distance.
	static constexpr double OriginOutOfRangeX = 60000.0;
	// The depth the late corrections reach once what a target follows changed, so several of them rewind behind the change.
	static constexpr double OriginChangeCorrectionSecondsBack = 1.0;
	// How far the server jumps an origin ahead of a switch away from it, and how long before the switch:
	// the client's forward run reads the frames in between before the jump reaches it.
	static constexpr double OriginJumpX = 300.0;
	static constexpr double OriginJumpSecondsBeforeSwitch = 0.4;
	// Seconds between two moves of a stepping server mover:
	// it lands once per step, and its slots in between hold no server state.
	static constexpr double MoverStepSeconds = 0.2;
	// How far the server moves the one-shot write target on its own, and how close the client must then come to it.
	static constexpr double ServerNudgeX = 200.0;
	static constexpr double NudgeTolerance = 5.0;
	// Time within which both sides make the one-shot write,
	// which the probe makes at one heartbeat count a few seconds into a run.
	static constexpr double OneShotWriteSeconds = 6.0;
	// The scale the server gives a predicted target on its own, and how close the client's copy must then come to it.
	static constexpr double ServerScale = 2.0;
	static constexpr double ScaleTolerance = 0.01;
	// How close a forward run's growth must be to the growth of its own delta time:
	// below the smallest step a replay could add, above what a restore leaves alone as equal.
	static constexpr double ScaleStepTolerance = 0.001;
	// The same for a forward run's move along X.
	static constexpr double WriteStepTolerance = 0.01;

	// A server-driven target the spec moves: placed by the server clock after every tick,
	// so its position is a function of time, never of ticks.
	// Its client copy's landings tell how far the client's head leads the server state it holds.
	struct FServerMover
	{
		verse::transform_component* Transform = nullptr;
		const verse::transform_component* ClientTransform = nullptr;
		double StartX = 0.0;
		double StartSeconds = 0.0;
		// Zero moves continuously.
		// Otherwise the mover jumps once per StepSeconds to where the clock puts it, landing once per step.
		double StepSeconds = 0.0;
	};
	FServerMover Mover;
	double NextCorrectionSeconds = 0.0;
	// While set, the depth the late corrections rewind to, instead of the one the mover's lead gives.
	TOptional<double> CorrectionSecondsBackOverride;

	// A client copy the spec moves after every observed tick by the client clock: local code outside the replay.
	// A fall is the copy found below where it was last placed, which only a replay could have done.
	struct FLocalMover
	{
		verse::transform_component* Transform = nullptr;
		double StartX = 0.0;
		double StartSeconds = 0.0;
		double LastPlacedX = 0.0;
		int32 Falls = 0;
		FString FallSummary;
	};
	FLocalMover LocalMover;
	// The client's lead over the mover's newest landed state at the last correction, for the log.
	TOptional<double> LastLeadSeconds;

	// The largest head correction a resimulation reported for the one-shot write target,
	// and the report subscription that collects it.
	FDelegateHandle ResimReportHandle;
	double OneShotHeadCorrectionCm = 0.0;

	// The largest scale error a correction past the thresholds reported for the write target,
	// and the report subscription that collects it: a played-back target reports no correction.
	FDelegateHandle CorrectionReportHandle;
	double WriteTargetScaleErr = 0.0;

	// What the run-end handler counts while a driven-write policy is under test:
	// the client handler's forward writes to the driven target, and how many of them landed on the client's copy.
	int32 DrivenForwardWrites = 0;
	int32 DrivenWritesLanded = 0;

	// Where a rewind put the transform component a predicted write added:
	// its local X at the start of a resimulation's first replayed run, before the handler writes anything, and that run's frame.
	// Recorded for every resimulation once a spec lets the client's prediction add the component.
	struct FAddedTransformRewind
	{
		uint64 Frame = 0;
		double X = 0.0;
	};
	TArray<FAddedTransformRewind> AddedTransformRewinds;
	bool bPreviousRunResimulating = false;
	// The misprediction timeout's corrections reported for that component while a spec listens for them.
	int32 AddedTransformTimeoutCorrections = 0;

	// What the client's read target composed over at the start of the replayed runs a test observes,
	// in place of the origin proxy replication left: the proxies of the replay's own,
	// how many of them sat inside the target's entity, the runs that did not find the replicated proxy in place,
	// and the resimulations those runs opened.
	TSet<FObjectKey> ResimulatedOriginProxies;
	int32 ResimulatedOriginProxiesInTargetEntity = 0;
	int32 ResimulatedRunsWithoutReplicatedProxy = 0;
	int32 ObservedResimulations = 0;
	uint64 LastObservedResimulatedFrame = 0;

	// One resimulation as the client probe saw it for a target: the X of its first and last replayed accesses,
	// the X of the last forward access before it, how many runs it replayed and the seconds they covered.
	struct FResimPass
	{
		uint64 Frame = 0;
		double FirstResimulatedX = 0.0;
		double LastResimulatedX = 0.0;
		double LastForwardX = 0.0;
		int32 ResimulatedRuns = 0;
		double ResimulatedSeconds = 0.0;
	};

	// Server and one client under Cadence.
	// The server has a replicated probe entity without a transform, so nothing here is tracked by accident,
	// carrying the transform probe, and under it the targets at the positions the probe finds them by.
	// The write targets land server state every frame once tracked,
	// and under the variable frame's always-resim cvar every landing of a predicted slot forces a resimulation,
	// so the read specs leave them out.
	// The one-shot write target is written once it exists, so only its spec creates it.
	// With NativeWrites the handler moves the write target through the probe's C++ native, never through the Verse extensions.
	// With NoTransformTarget a replicated child without a transform component exists for the specs whose write would give it one.
	// With OriginWriteTarget a second entity follows the origin entity, for the spec whose write to it a client refuses.
	// With IdentityOrigin an entity sits at the probe's own place,
	// an origin the refusal specs give the descendant parent without moving it.
	// With NoTransformUnderOrigin the child without a transform component sits under the descendant parent instead.
	// With ScaleWriteTarget a target the handler grows exists, its transform replication off from the end of the setup,
	// so nothing corrects its scale.
	bool SetUpWorlds(EProbeWorlds Worlds)
	{
		const bool bWithWriteTargets = EnumHasAnyFlags(Worlds, EProbeWorlds::WriteTargets);
		const bool bWithOneShotWriteTarget = EnumHasAnyFlags(Worlds, EProbeWorlds::OneShotWriteTarget);
		const bool bWritesNatively = EnumHasAnyFlags(Worlds, EProbeWorlds::NativeWrites);
		const bool bWithNoTransformUnderOrigin = EnumHasAnyFlags(Worlds, EProbeWorlds::NoTransformUnderOrigin);
		const bool bWithNoTransformTarget = EnumHasAnyFlags(Worlds, EProbeWorlds::NoTransformTarget) || bWithNoTransformUnderOrigin;
		const bool bWithOriginWriteTarget = EnumHasAnyFlags(Worlds, EProbeWorlds::OriginWriteTarget);
		const bool bWithIdentityOrigin = EnumHasAnyFlags(Worlds, EProbeWorlds::IdentityOrigin);
		const bool bWithScaleWriteTarget = EnumHasAnyFlags(Worlds, EProbeWorlds::ScaleWriteTarget);
		ServerProbeEntity = nullptr;
		ClientProbe = nullptr;
		ServerRead = nullptr;
		ServerWrite = nullptr;
		ServerUnreplicatedWrite = nullptr;
		ServerDescendantParent = nullptr;
		ServerDescendant = nullptr;
		ClientRead = nullptr;
		ClientWrite = nullptr;
		ClientUnreplicatedWrite = nullptr;
		ClientDescendantParent = nullptr;
		ClientDescendant = nullptr;
		ServerLateRead = nullptr;
		ClientLateRead = nullptr;
		ServerProbe = nullptr;
		ServerOriginRead = nullptr;
		ServerOrigin = nullptr;
		ClientOriginRead = nullptr;
		ClientOrigin = nullptr;
		ServerOneShotWrite = nullptr;
		ClientOneShotWrite = nullptr;
		ServerNoTransform = nullptr;
		ClientNoTransform = nullptr;
		ServerOriginWrite = nullptr;
		ClientOriginWrite = nullptr;
		ServerIdentityOrigin = nullptr;
		ClientIdentityOrigin = nullptr;
		ServerScaleWrite = nullptr;
		ClientScaleWrite = nullptr;
		ServerOtherOrigin = nullptr;
		ClientOtherOrigin = nullptr;
		CorrectionSecondsBackOverride.Reset();
		OneShotHeadCorrectionCm = 0.0;
		WriteTargetScaleErr = 0.0;
		AddedTransformRewinds.Reset();
		bPreviousRunResimulating = false;
		AddedTransformTimeoutCorrections = 0;
		ResimulatedOriginProxies.Reset();
		ResimulatedOriginProxiesInTargetEntity = 0;
		ResimulatedRunsWithoutReplicatedProxy = 0;
		ObservedResimulations = 0;
		LastObservedResimulatedFrame = 0;
		Mover = FServerMover();
		LocalMover = FLocalMover();
		LastLeadSeconds.Reset();

		if (!SetUpFixture(SetupNetTests))
		{
			return false;
		}

		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;

			// Predicts reads GWorld to tell server from client, and the probe is a server object.
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);

			verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
			if (!TestNotNull(TEXT("Fixture setup: server simulation entity"), ServerSim))
			{
				return false;
			}
			ServerProbeEntity = FEntityAutomationAccess::CreateEntity(ServerSim);
			if (!TestNotNull(TEXT("Fixture setup: probe entity"), ServerProbeEntity))
			{
				return false;
			}
			UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerProbeEntity);
			ServerProbe = ServerProbeEntity->CreateComponentNative<verse::predicts_transform_probe>();

			ServerRead = CreateTarget(ServerProbeEntity, ReadY);
			if (bWithWriteTargets)
			{
				ServerWrite = CreateTarget(ServerProbeEntity, WriteY);
				ServerUnreplicatedWrite = CreateTarget(ServerProbeEntity, UnreplicatedWriteY);
			}
			ServerDescendantParent = CreateTarget(ServerProbeEntity, DescendantParentY);
			ServerDescendant = ServerDescendantParent != nullptr ? CreateTarget(ServerDescendantParent, 0.0) : nullptr;
			ServerLateRead = CreateTarget(ServerProbeEntity, LateReadY);
			ServerOrigin = CreateTarget(ServerProbeEntity, OriginY);
			ServerOriginRead = CreateTarget(ServerProbeEntity, OriginReadY);
			if (bWithOneShotWriteTarget)
			{
				ServerOneShotWrite = CreateTarget(ServerProbeEntity, OneShotWriteY);
			}
			if (bWithNoTransformTarget)
			{
				// A replicated child with no transform component: the write under test is what would give it one.
				// Under the descendant parent when a spec wants that component origin-based from its first write.
				verse::entity* NoTransformParent = bWithNoTransformUnderOrigin ? ServerDescendantParent : ServerProbeEntity;
				ServerNoTransform = NoTransformParent != nullptr ? FEntityAutomationAccess::CreateEntity(NoTransformParent) : nullptr;
				if (ServerNoTransform != nullptr)
				{
					UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerNoTransform);
				}
			}
			if (bWithOriginWriteTarget)
			{
				ServerOriginWrite = CreateTarget(ServerProbeEntity, OriginWriteY);
			}
			if (bWithIdentityOrigin)
			{
				ServerIdentityOrigin = CreateTarget(ServerProbeEntity, 0.0);
			}
			if (bWithScaleWriteTarget)
			{
				ServerScaleWrite = CreateTarget(ServerProbeEntity, ScaleWriteY);
			}
			if (!TestTrue(TEXT("Fixture setup: the target entities"), ServerRead && ServerDescendantParent && ServerDescendant && ServerLateRead && ServerOrigin && ServerOriginRead && (!bWithWriteTargets || (ServerWrite && ServerUnreplicatedWrite)) && (!bWithOneShotWriteTarget || ServerOneShotWrite) && (!bWithNoTransformTarget || ServerNoTransform) && (!bWithOriginWriteTarget || ServerOriginWrite) && (!bWithIdentityOrigin || ServerIdentityOrigin) && (!bWithScaleWriteTarget || ServerScaleWrite)))
			{
				return false;
			}
		}
		// The origin read target's global, and the origin write target's when it exists,
		// follow the origin entity, a sibling, not their parent.
		// Set on the server, the origin proxy replicates it.
		// Setting an origin keeps the global and re-derives the local against the origin,
		// and the probe finds the target by its local Y, so the local is set again:
		// the targets then sit OriginReadY and OriginWriteY from the origin.
		CallOn(Fixture.ServerContext.World, [this, bWritesNatively]()
		{
			ServerProbe->SetOriginEntity(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerOriginRead), TNonNullPtr<verse::entity>(ServerOrigin));
			if (ServerOriginWrite != nullptr)
			{
				ServerProbe->SetOriginEntity(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerOriginWrite), TNonNullPtr<verse::entity>(ServerOrigin));
			}
			if (bWritesNatively)
			{
				ServerProbe->SetWritesNatively(verse::FExecutionContext::GetActiveContext(), true);
			}
		});
		ServerOriginRead->GetComponentByType<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(0.0, UE::CadenceSceneGraphTests::PredictedTransformTargets::OriginReadY, 0.0)));
		if (ServerOriginWrite != nullptr)
		{
			ServerOriginWrite->GetComponentByType<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(0.0, UE::CadenceSceneGraphTests::PredictedTransformTargets::OriginWriteY, 0.0)));
		}

		const bool bEngaged = TickUntilWithin([this]()
		{
			return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World) != nullptr;
		}, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: Cadence engaged on the server and the client within %.0f s"), MaxSetupSeconds), bEngaged))
		{
			return false;
		}

		// Every entity must replicate, Predicts must deliver the handler (batched every 0.1 s)
		// and the client must have run it against every target the handler touches before a spec exposes anything.
		const EPredictedTransformTarget WriteAccess = bWritesNatively ? EPredictedTransformTarget::NativeWrite : EPredictedTransformTarget::Write;
		const bool bClientReady = TickUntilWithin([this, bWithWriteTargets, bWithOneShotWriteTarget, bWithNoTransformTarget, bWithOriginWriteTarget, bWithIdentityOrigin, bWithScaleWriteTarget, WriteAccess]()
		{
			FindClientObjects();
			if (ClientProbe == nullptr)
			{
				return false;
			}
			const bool bWriteTargetsReady = !bWithWriteTargets || (ClientWrite && ClientUnreplicatedWrite
				&& ClientProbe->CountAccesses(WriteAccess, /*bResimulating*/ false) > 0
				&& ClientProbe->CountAccesses(EPredictedTransformTarget::UnreplicatedWrite, /*bResimulating*/ false) > 0);
			const bool bScaleWriteTargetReady = !bWithScaleWriteTarget || (ClientScaleWrite
				&& ClientProbe->CountAccesses(EPredictedTransformTarget::ScaleWrite, /*bResimulating*/ false) > 0);
			return ClientRead && ClientDescendantParent && ClientDescendant && ClientLateRead && ClientOrigin && ClientOriginRead && (!bWithOneShotWriteTarget || ClientOneShotWrite) && (!bWithNoTransformTarget || ClientNoTransform)
				&& (!bWithOriginWriteTarget || ClientOriginWrite) && (!bWithIdentityOrigin || ClientIdentityOrigin)
				&& ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) > 0
				&& ClientProbe->CountAccesses(EPredictedTransformTarget::DescendantRead, /*bResimulating*/ false) > 0
				&& bWriteTargetsReady && bScaleWriteTargetReady;
		}, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client has the probe and the targets and ran the <predicts> handler against every one within %.0f s.\n%s"),
			MaxSetupSeconds, ClientProbe ? *ClientProbe->Dump() : TEXT("<no client probe>")), bClientReady))
		{
			return false;
		}
		if (!TestTrue(TEXT("Fixture setup: the client descendant is under the client descendant parent"), ClientDescendant->GetEntity()->GetParentNative() == ClientDescendantParent->GetEntity()))
		{
			return false;
		}

		// Off only now: a transform that never replicated leaves the client's copy at the origin,
		// where the probe cannot find it.
		// From here on the client's copy is driven by the predicted writes alone, and the server never corrects it.
		/** The client's copy is told too, as a system that drives a transform tells both sides: a client cannot see the server's switch, and its misprediction timeout would put a transform it believes replicated back to the last state it was sent. */
		if (bWithWriteTargets)
		{
			ServerUnreplicatedWrite->GetComponentByType<verse::transform_component>()->DisableTransformReplication();
			if (ClientUnreplicatedWrite != nullptr)
			{
				ClientUnreplicatedWrite->DisableTransformReplication();
			}
		}
		if (bWithScaleWriteTarget)
		{
			ServerScaleWrite->GetComponentByType<verse::transform_component>()->DisableTransformReplication();
			if (ClientScaleWrite != nullptr)
			{
				ClientScaleWrite->DisableTransformReplication();
			}
		}
		NextCorrectionSeconds = ServerSeconds();
		return true;
	}

	// A replicated child of Parent with a transform at (0, Y, 0).
	verse::entity* CreateTarget(verse::entity* Parent, double Y)
	{
		verse::entity* Target = FEntityAutomationAccess::CreateEntity(Parent);
		if (Target == nullptr)
		{
			return nullptr;
		}
		UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Target);
		Target->CreateComponentNative<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(0.0, Y, 0.0)));
		return Target;
	}

	void FindClientObjects()
	{
		if (!Fixture.TestWorld.IsValid())
		{
			return;
		}
		auto ClientTransformOf = [this](verse::entity* ServerEntity) -> verse::transform_component*
		{
			verse::entity* ClientEntity = ServerEntity != nullptr ? Fixture.TestWorld->FindReplicatedObjectOnClient(ServerEntity, Fixture.ClientId) : nullptr;
			return ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::transform_component>() : nullptr;
		};
		if (ClientProbe == nullptr && ServerProbeEntity != nullptr)
		{
			if (verse::entity* ClientProbeEntity = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerProbeEntity, Fixture.ClientId))
			{
				ClientProbe = ClientProbeEntity->GetComponentByType<verse::predicts_transform_probe>();
			}
		}
		if (ClientRead == nullptr)
		{
			ClientRead = ClientTransformOf(ServerRead);
		}
		if (ClientWrite == nullptr)
		{
			ClientWrite = ClientTransformOf(ServerWrite);
		}
		if (ClientUnreplicatedWrite == nullptr)
		{
			ClientUnreplicatedWrite = ClientTransformOf(ServerUnreplicatedWrite);
		}
		if (ClientDescendantParent == nullptr)
		{
			ClientDescendantParent = ClientTransformOf(ServerDescendantParent);
		}
		if (ClientDescendant == nullptr)
		{
			ClientDescendant = ClientTransformOf(ServerDescendant);
		}
		if (ClientLateRead == nullptr)
		{
			ClientLateRead = ClientTransformOf(ServerLateRead);
		}
		if (ClientOrigin == nullptr)
		{
			ClientOrigin = ClientTransformOf(ServerOrigin);
		}
		if (ClientOriginRead == nullptr)
		{
			ClientOriginRead = ClientTransformOf(ServerOriginRead);
		}
		if (ClientOneShotWrite == nullptr)
		{
			ClientOneShotWrite = ClientTransformOf(ServerOneShotWrite);
		}
		if (ClientNoTransform == nullptr && ServerNoTransform != nullptr)
		{
			ClientNoTransform = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerNoTransform, Fixture.ClientId);
		}
		if (ClientOriginWrite == nullptr)
		{
			ClientOriginWrite = ClientTransformOf(ServerOriginWrite);
		}
		if (ClientIdentityOrigin == nullptr && ServerIdentityOrigin != nullptr)
		{
			ClientIdentityOrigin = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerIdentityOrigin, Fixture.ClientId);
		}
		if (ClientScaleWrite == nullptr)
		{
			ClientScaleWrite = ClientTransformOf(ServerScaleWrite);
		}
		if (ClientOtherOrigin == nullptr)
		{
			ClientOtherOrigin = ClientTransformOf(ServerOtherOrigin);
		}
	}

	// The origin read target is handed to the handler from here on, on the server and on the client alike.
	void ExposeOriginRead()
	{
		ServerProbe->bOriginReadTargetExposed = true;
		ClientProbe->bOriginReadTargetExposed = true;
	}

	bool IsTrackedOnClient(const verse::transform_component* Transform) const
	{
		const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		return StateCache != nullptr && StateCache->IsTracked(Transform);
	}

	// Whether the client's ring for Transform holds a server state in any frame it can still hold.
	bool HasLandedSlot(const verse::transform_component* Transform) const
	{
		const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		const uint64 Newest = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1;
		for (uint64 Back = 0; StateCache != nullptr && Back <= Newest && Back < static_cast<uint64>(UE::Cadence::HistoryFrames); ++Back)
		{
			FCadenceAuthoritativeSlot Slot;
			if (StateCache->ReadAuthoritativeSlot(Transform, Newest - Back, Slot) && Slot.bSummaryAuthoritative)
			{
				return true;
			}
		}
		return false;
	}

	// The server gives the descendant parent the identity origin, which moves it nowhere, and the client follows:
	// the descendant parent and everything under it are origin-based from then on.
	// False, the error added, when the change did not land on the client.
	bool GiveDescendantParentTheIdentityOrigin()
	{
		CallOn(Fixture.ServerContext.World, [this]()
		{
			ServerProbe->SetOriginEntity(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerDescendantParent), TNonNullPtr<verse::entity>(ServerIdentityOrigin));
		});
		const bool bOriginLanded = TickUntilWithin([this]() { return verse::transform_component::GetOriginParentEntity(ClientDescendantParent->GetEntity()) == ClientIdentityOrigin; }, MaxSetupSeconds);
		return TestTrue(FString::Printf(TEXT("the descendant parent's origin landed on the client within %.0f s"), MaxSetupSeconds), bOriginLanded);
	}

	// The server gives ServerEntity the probe's sound, which replicates, and the client's handler plays it from then on.
	// Only the client's probe is handed the entity, so every play is the client's own prediction.
	// False when nothing can be played: the error added, or the skip noted when this run has no sound at all.
	bool GiveSoundAndPlayItOnTheClient(verse::entity* ServerEntity, verse::transform_component* ClientTransform)
	{
		// Without sound a sound_component presents nothing, and its Play then reads no transform.
		if (!GEngine->UseSound())
		{
			AddInfo(TEXT("skipped: this run has no sound, so a sound presents nothing and its Play reads no transform"));
			return false;
		}
		if (!PresentSoundsThroughAudioComponents())
		{
			return false;
		}
		CallOn(Fixture.ServerContext.World, [this, ServerEntity]()
		{
			ServerProbe->GiveSound(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerEntity));
		});
		verse::entity* ClientEntity = ClientTransform->GetEntity();
		TickUntilWithin([ClientEntity]() { return ClientEntity->GetComponentByType<verse::sound_component>() != nullptr; }, MaxSetupSeconds);
		verse::sound_component* ClientSound = ClientEntity->GetComponentByType<verse::sound_component>();
		if (!TestNotNull(*FString::Printf(TEXT("the sound replicated to the client within %.0f s"), MaxSetupSeconds), ClientSound))
		{
			return false;
		}
		// The audio component is what Play moves to the entity: without one the play under test reads nothing.
		UAudioComponent* ClientAudio = ClientSound->GetAudioComponent();
		if (!TestNotNull(TEXT("the client's sound has an audio component to move to its entity"), ClientAudio))
		{
			return false;
		}
		// The handler plays it every run: muted, so a run on a machine with speakers stays silent.
		ClientAudio->SetVolumeMultiplier(0.0f);
		ClientProbe->SoundEntity = ClientEntity;
		return true;
	}

	// The server gives ServerEntity the probe's mesh, which replicates, and the client's handler asks for its bounds from then on.
	// Only the client's probe is handed the entity, so every query is the client's own prediction.
	// False, the error added, when the client's mesh did not reach its world: out of it, the bounds come from the transform whatever is drawn.
	bool GiveMeshAndQueryItsBoundsOnTheClient(verse::entity* ServerEntity, verse::transform_component* ClientTransform)
	{
		CallOn(Fixture.ServerContext.World, [this, ServerEntity]()
		{
			ServerProbe->GiveMesh(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerEntity));
		});
		verse::entity* ClientEntity = ClientTransform->GetEntity();
		const bool bInWorld = TickUntilWithin([ClientEntity]()
		{
			verse::mesh_component* ClientMesh = ClientEntity->GetComponentByType<verse::mesh_component>();
			// Whichever implementation presents the mesh, the Mass one by default
			FMeshEntityComponentBaseImpl* ClientImpl = ClientMesh != nullptr ? ClientMesh->GetImplementationAs<FMeshEntityComponentBaseImpl>() : nullptr;
			return ClientImpl != nullptr && ClientImpl->IsAddedToWorld();
		}, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("the mesh replicated to the client and is in its world within %.0f s"), MaxSetupSeconds), bInWorld))
		{
			return false;
		}
		ClientProbe->BoundsEntity = ClientEntity;
		return true;
	}

	// From now on ServerEntity moves at ServerSpeedX along X by the server clock; ClientTransform is its client copy.
	void StartMoving(verse::entity* ServerEntity, const verse::transform_component* ClientTransform, double StepSeconds = 0.0)
	{
		Mover.Transform = ServerEntity->GetComponentByType<verse::transform_component>();
		Mover.ClientTransform = ClientTransform;
		Mover.StartX = Mover.Transform->GetLocalFTransform().GetLocation().X;
		Mover.StartSeconds = ServerSeconds();
		Mover.StepSeconds = StepSeconds;
		LastLeadSeconds.Reset();
	}

	// From now on the spec moves ClientTransform itself after every observed tick, at ServerSpeedX by the client clock.
	void StartMovingLocally(verse::transform_component* ClientTransform)
	{
		LocalMover.Transform = ClientTransform;
		LocalMover.StartX = ClientTransform->GetLocalFTransform().GetLocation().X;
		LocalMover.StartSeconds = Fixture.ClientContext.World->GetTimeSeconds();
		LocalMover.LastPlacedX = LocalMover.StartX;
		LocalMover.Falls = 0;
		LocalMover.FallSummary.Reset();
	}

	// After each observed tick: the mover where the server clock puts it,
	// and the late correction when its time has come.
	void OnObservedTick()
	{
		if (Mover.Transform != nullptr)
		{
			FTransform Moved = Mover.Transform->GetLocalFTransform();
			FVector Location = Moved.GetLocation();
			const double Elapsed = ServerSeconds() - Mover.StartSeconds;
			const double Travelled = Mover.StepSeconds > 0.0 ? FMath::FloorToDouble(Elapsed / Mover.StepSeconds) * Mover.StepSeconds : Elapsed;
			Location.X = Mover.StartX + ServerSpeedX * Travelled;
			Moved.SetLocation(Location);
			Mover.Transform->SetLocalFTransform(Moved);
		}
		if (LocalMover.Transform != nullptr)
		{
			FTransform Placed = LocalMover.Transform->GetLocalFTransform();
			const double FoundX = Placed.GetLocation().X;
			if (FoundX < LocalMover.LastPlacedX - 0.01)
			{
				++LocalMover.Falls;
				if (LocalMover.Falls <= 6)
				{
					LocalMover.FallSummary += FString::Printf(TEXT(" [%.1f after placing %.1f]"), FoundX, LocalMover.LastPlacedX);
				}
			}
			FVector Location = Placed.GetLocation();
			Location.X = LocalMover.StartX + ServerSpeedX * (Fixture.ClientContext.World->GetTimeSeconds() - LocalMover.StartSeconds);
			Placed.SetLocation(Location);
			LocalMover.Transform->SetLocalFTransform(Placed);
			LocalMover.LastPlacedX = Location.X;
		}
		if (ServerSeconds() >= NextCorrectionSeconds)
		{
			// With a mover the correction reaches HistorySeconds behind its newest landed state:
			// the client's head leads that state by the time its prediction runs ahead of the server,
			// so a depth measured from the head would reach that much less history.
			// While nothing landed for the mover yet, the fixed depth keeps the client resimulating.
			double SecondsBack = CorrectionSecondsBack;
			if (Mover.ClientTransform != nullptr)
			{
				LastLeadSeconds = LeadSecondsOf(Mover.ClientTransform);
				if (LastLeadSeconds.IsSet())
				{
					SecondsBack = LastLeadSeconds.GetValue() + HistorySeconds;
				}
			}
			CorrectPredictedVarsSecondsBehindHead(ClientProbe, CorrectionSecondsBackOverride.Get(SecondsBack));
			NextCorrectionSeconds += CorrectionEverySeconds;
		}
	}

	// Seconds of the mover's motion and of late corrections.
	void ObserveForSeconds(double Seconds)
	{
		TickForSeconds(Seconds, [this]() { OnObservedTick(); });
	}

	// Ticks until Predicate holds or MaxSeconds passed, the mover moving and the corrections firing meanwhile.
	bool ObserveUntilWithin(TFunctionRef<bool()> Predicate, double MaxSeconds)
	{
		return TickUntilWithin(Predicate, MaxSeconds, [this]() { OnObservedTick(); });
	}

	int32 CountLateReads() const
	{
		return ClientProbe->CountAccesses(EPredictedTransformTarget::LateRead, /*bResimulating*/ true) + ClientProbe->CountAccesses(EPredictedTransformTarget::LateRead, /*bResimulating*/ false);
	}

	// Exposes the late read target so that its first access is a replayed one: to replayed runs first and,
	// once that read is recorded, to forward runs too, so the head value a replay is compared with exists.
	// The target moves by the server clock from the start.
	// False, the error added, when it did not come about; OutGateOpened is the access index the gate opened at.
	bool OpenLateReadTargetInAResim(int32& OutGateOpened)
	{
		StartMoving(ServerLateRead, ClientLateRead);
		ObserveForSeconds(RegistrationSeconds);
		if (!TestFalse(FString::Printf(TEXT("the late target, untouched by predicted code, is not tracked after %.1f s of motion and corrections"), RegistrationSeconds), IsTrackedOnClient(ClientLateRead)))
		{
			return false;
		}
		ClientProbe->bLateReadTargetInResims = true;
		OutGateOpened = ClientProbe->Accesses.Num();
		const bool bRead = ObserveUntilWithin([this]() { return CountLateReads() > 0; }, RegistrationSeconds);
		if (!TestTrue(FString::Printf(TEXT("the handler read the late target within %.1f s of exposing it to replayed runs\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bRead))
		{
			return false;
		}
		// Judged without the probe's own gate: a rewind runs frames older than the forward run recorded before it.
		const int32 FirstIndex = ClientProbe->Accesses.IndexOfByPredicate([](const FPredictedTransformAccess& Access) { return Access.Target == EPredictedTransformTarget::LateRead; });
		const FPredictedTransformAccess& First = ClientProbe->Accesses[FirstIndex];
		const FPredictedTransformAccess* ForwardBefore = nullptr;
		for (int32 Index = FirstIndex - 1; Index >= 0 && ForwardBefore == nullptr; --Index)
		{
			if (!ClientProbe->Accesses[Index].bResimulating)
			{
				ForwardBefore = &ClientProbe->Accesses[Index];
			}
		}
		if (!TestTrue(FString::Printf(TEXT("the first read of the late target (frame %llu) ran in a rewind, behind the forward run recorded before it (frame %llu)\n%s"),
			(unsigned long long)First.Frame, (unsigned long long)(ForwardBefore != nullptr ? ForwardBefore->Frame : 0), *ClientProbe->Dump()), ForwardBefore != nullptr && First.Frame < ForwardBefore->Frame))
		{
			return false;
		}
		ClientProbe->bLateReadTargetInForwardRuns = true;
		return true;
	}

	// Seconds between two client frames: the variable frame records each frame's dt.
	// A Fixed Tick frame is one physics step.
	static double SecondsBetweenFrames(const UCadenceStateCacheSubsystem& StateCache, UWorld* ClientWorld, uint64 From, uint64 To)
	{
		if (!UCadenceSubsystem::IsVariableFrame(ClientWorld))
		{
			return static_cast<double>(To - From) * UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
		}
		double Seconds = 0.0;
		for (uint64 Frame = From + 1; Frame <= To; ++Frame)
		{
			const FCadenceFrameMeta* Meta = StateCache.FindFrameMeta(Frame);
			Seconds += Meta != nullptr ? Meta->FrameDt : 0.0;
		}
		return Seconds;
	}

	// The newest client frame a server state landed in for Target.
	// Unset while nothing landed.
	TOptional<uint64> NewestLandedFrameOf(const verse::transform_component* Target) const
	{
		UWorld* ClientWorld = Fixture.ClientContext.World;
		const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
		const uint64 Head = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld);
		for (uint64 Frame = Head; StateCache != nullptr && Frame > 0 && Head - Frame < static_cast<uint64>(UE::Cadence::HistoryFrames); --Frame)
		{
			FCadenceAuthoritativeSlot Slot;
			if (StateCache->ReadAuthoritativeSlot(Target, Frame, Slot) && Slot.bSummaryAuthoritative)
			{
				return Frame;
			}
		}
		return TOptional<uint64>();
	}

	// How far the client's head runs ahead of the newest server state landed for Target,
	// in seconds: the time the client predicts ahead of the server so its inputs reach it in time.
	// Unset while nothing landed.
	TOptional<double> LeadSecondsOf(const verse::transform_component* Target) const
	{
		const TOptional<uint64> Landed = NewestLandedFrameOf(Target);
		if (!Landed.IsSet())
		{
			return TOptional<double>();
		}
		UWorld* ClientWorld = Fixture.ClientContext.World;
		return SecondsBetweenFrames(*UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld), ClientWorld, Landed.GetValue(), UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld));
	}

	// Dips in the client's replayed reads of Target from access index From on, a pass being consecutive replayed reads:
	// a replayed read lower than the one before it in the same pass.
	// A server-driven target only moves forward, so a dip is state older than the previous read's.
	// OutClimbingPasses counts the passes whose reads rose at least once, Summary names the first dips.
	int32 CountResimulatedDips(EPredictedTransformTarget Target, int32 From, int32& OutClimbingPasses, FString& Summary) const
	{
		int32 Dips = 0;
		OutClimbingPasses = 0;
		bool bClimbed = false;
		TOptional<double> Previous;
		for (int32 Index = From; Index < ClientProbe->Accesses.Num(); ++Index)
		{
			const FPredictedTransformAccess& Access = ClientProbe->Accesses[Index];
			if (Access.Target != Target)
			{
				continue;
			}
			if (!Access.bResimulating)
			{
				OutClimbingPasses += bClimbed ? 1 : 0;
				bClimbed = false;
				Previous.Reset();
				continue;
			}
			if (Previous.IsSet())
			{
				if (Access.X < Previous.GetValue() - 0.01)
				{
					++Dips;
					if (Dips <= 6)
					{
						Summary += FString::Printf(TEXT(" [frame %llu: %.1f after %.1f]"), (unsigned long long)Access.Frame, Access.X, Previous.GetValue());
					}
				}
				else if (Access.X > Previous.GetValue() + 0.01)
				{
					bClimbed = true;
				}
			}
			Previous = Access.X;
		}
		OutClimbingPasses += bClimbed ? 1 : 0;
		return Dips;
	}

	// The resimulations the client probe recorded for Target from access index From on,
	// each one starting at the first replayed access after a forward one.
	TArray<FResimPass> ResimPasses(EPredictedTransformTarget Target, int32 From) const
	{
		TArray<FResimPass> Passes;
		TOptional<double> LastForwardX;
		bool bPreviousResimulating = false;
		bool bPassOpen = false;
		for (int32 Index = 0; Index < ClientProbe->Accesses.Num(); ++Index)
		{
			const FPredictedTransformAccess& Access = ClientProbe->Accesses[Index];
			if (Access.Target != Target)
			{
				continue;
			}
			if (!Access.bResimulating)
			{
				LastForwardX = Access.X;
				bPassOpen = false;
			}
			else if (Index >= From && LastForwardX.IsSet())
			{
				if (!bPreviousResimulating)
				{
					Passes.Add(FResimPass{ Access.Frame, Access.X, Access.X, LastForwardX.GetValue(), 0, 0.0 });
					bPassOpen = true;
				}
				if (bPassOpen)
				{
					FResimPass& Pass = Passes.Last();
					Pass.LastResimulatedX = Access.X;
					Pass.ResimulatedSeconds += Access.DeltaTime;
					++Pass.ResimulatedRuns;
				}
			}
			bPreviousResimulating = Access.bResimulating;
		}
		return Passes;
	}

	// Counts the passes whose first replayed X is not below the head, Strictly, or is past it.
	// Fills Summary with the first offending pass.
	int32 CountPassesNotBehindHead(const TArray<FResimPass>& Passes, bool bStrictly, FString& Summary) const
	{
		int32 Count = 0;
		for (const FResimPass& Pass : Passes)
		{
			const bool bBehind = bStrictly ? (Pass.FirstResimulatedX < Pass.LastForwardX) : (Pass.FirstResimulatedX <= Pass.LastForwardX + UE_DOUBLE_KINDA_SMALL_NUMBER);
			if (!bBehind)
			{
				if (Count == 0)
				{
					Summary = FString::Printf(TEXT("first offending pass: replayed %.1f at frame %llu, head %.1f"), Pass.FirstResimulatedX, (unsigned long long)Pass.Frame, Pass.LastForwardX);
				}
				++Count;
			}
		}
		return Count;
	}

	// ServerEntity moves at ServerSpeedX by the server clock while the probe reads Target.
	// The target's server states land behind the head by the client's lead,
	// and the resimulations the model has of its own rewind no deeper than the newest of them,
	// so a replay never holds an older landing of its own accord.
	// The late correction, landing HistorySeconds behind the newest landed state,
	// is what puts landed history inside the replay window in both models.
	// A replay reaching behind the landings reads the target's history:
	// its first read is the position landed at the rewind slot, below the newest one the head shows by
	// that history's worth of the server's motion, and its reads climb through the landed frames back to the head.
	// A landing for a frame no prediction wrote is applied at head
	// and judged by nothing, so no replay starts above the head.
	void CheckResimulatedReadsStartBehindHead(EPredictedTransformTarget Target, verse::entity* ServerEntity, const verse::transform_component* ClientMover)
	{
		StartMoving(ServerEntity, ClientMover);
		// Settle: the registration a read should cause and a ring filled behind it, the target moving all along.
		ObserveForSeconds(RegistrationSeconds);
		const int32 From = ClientProbe->Accesses.Num();
		ObserveForSeconds(ObservationSeconds);
		CheckReadPasses(Target, From);
	}

	// The read expectations over the resimulations recorded for Target from access index From on.
	// The info line lists them all.
	void CheckReadPasses(EPredictedTransformTarget Target, int32 From)
	{
		const TArray<FResimPass> Passes = ResimPasses(Target, From);
		const double Tolerance = ServerSpeedX * ToleranceSeconds;
		int32 AboveHead = 0;
		int32 NotBackAtHead = 0;
		const FResimPass* Deepest = nullptr;
		FString Summary;
		FString PassSummary;
		for (const FResimPass& Pass : Passes)
		{
			const double Depth = Pass.LastForwardX - Pass.FirstResimulatedX;
			const bool bAbove = Depth < -Tolerance;
			const bool bNotBack = Depth > Tolerance && FMath::Abs(Pass.LastResimulatedX - Pass.LastForwardX) > Tolerance;
			AboveHead += bAbove ? 1 : 0;
			NotBackAtHead += bNotBack ? 1 : 0;
			if (Summary.IsEmpty() && (bAbove || bNotBack))
			{
				Summary = FString::Printf(TEXT("first offending pass: frame %llu, %d runs over %.3f s, head %.1f, replayed %.1f to %.1f"), (unsigned long long)Pass.Frame, Pass.ResimulatedRuns, Pass.ResimulatedSeconds, Pass.LastForwardX, Pass.FirstResimulatedX, Pass.LastResimulatedX);
			}
			if (Deepest == nullptr || Depth > Deepest->LastForwardX - Deepest->FirstResimulatedX)
			{
				Deepest = &Pass;
			}
			if (PassSummary.Len() < 900)
			{
				PassSummary += FString::Printf(TEXT(" [frame %llu, %d runs over %.3f s: head %.1f, replayed %.1f to %.1f]"), (unsigned long long)Pass.Frame, Pass.ResimulatedRuns, Pass.ResimulatedSeconds, Pass.LastForwardX, Pass.FirstResimulatedX, Pass.LastResimulatedX);
			}
		}
		const double DeepestSeconds = Deepest != nullptr ? (Deepest->LastForwardX - Deepest->FirstResimulatedX) / ServerSpeedX : 0.0;
		AddInfo(FString::Printf(TEXT("%d resimulations in %.1f s; the client's head leads the target's newest landed state by %.3f s; the deepest replay starts %.3f s of the server's motion below the head, the corrections landing %.2f s behind the newest landing; passes:%s"),
			Passes.Num(), ObservationSeconds, LastLeadSeconds.Get(0.0), DeepestSeconds, HistorySeconds, *PassSummary));

		TestTrue(FString::Printf(TEXT("at least one resimulation replayed the target within %.1f s\n%s"), ObservationSeconds, *ClientProbe->Dump()), Passes.Num() >= 1);
		TestEqual(FString::Printf(TEXT("no replay starts its reads above the head (within %.0f units): %d did; %s\n%s"), Tolerance, AboveHead, *Summary, *ClientProbe->Dump()), AboveHead, 0);
		TestTrue(FString::Printf(TEXT("the deepest replay reads the %.2f s of landed history the correction reached behind the newest landing, within %.2f s; got %.3f s with the head leading by %.3f s\n%s"), HistorySeconds, ToleranceSeconds, DeepestSeconds, LastLeadSeconds.Get(0.0), *ClientProbe->Dump()),
			FMath::Abs(DeepestSeconds - HistorySeconds) <= ToleranceSeconds);
		TestEqual(FString::Printf(TEXT("every replay that starts below the head climbs back to it through the landed frames: %d ended more than %.0f units away; %s\n%s"), NotBackAtHead, Tolerance, *Summary, *ClientProbe->Dump()), NotBackAtHead, 0);
	}

	// A replicated sibling of the targets at (OtherOriginX, Y, 0), for a test to switch a target's origin to.
	// Y is where the origin the target follows today stands, so the switch keeps the local Y the probe finds the target by.
	// False, the error added, when the client did not get it in time.
	bool CreateOtherOrigin(double Y)
	{
		{
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			ServerOtherOrigin = CreateTarget(ServerProbeEntity, Y);
		}
		if (!TestNotNull(TEXT("the other origin entity"), ServerOtherOrigin))
		{
			return false;
		}
		ServerOtherOrigin->GetComponentByType<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(OtherOriginX, Y, 0.0)));
		const bool bReplicated = ObserveUntilWithin([this]()
		{
			FindClientObjects();
			return ClientOtherOrigin != nullptr;
		}, MaxSetupSeconds);
		return TestTrue(FString::Printf(TEXT("the client got the other origin within %.0f s"), MaxSetupSeconds), bReplicated);
	}

	// What a test hands a target as its origin: the entity itself, which replicates through an entity_origin_proxy,
	// or an entity_origin object, the form projects uploaded before 4400 still give, which is its own origin proxy.
	enum class EOriginGivenAs : uint8
	{
		Entity,
		EntityOriginObject
	};

	// The server gives ServerTarget the origin ServerOriginEntity as GivenAs, keeping the target's global.
	void GiveOriginOnServer(verse::entity* ServerTarget, verse::entity* ServerOriginEntity, EOriginGivenAs GivenAs)
	{
		CallOn(Fixture.ServerContext.World, [this, ServerTarget, ServerOriginEntity, GivenAs]()
		{
			const TNonNullPtr<verse::entity> Target(ServerTarget);
			const TNonNullPtr<verse::entity> Origin(ServerOriginEntity);
			if (GivenAs == EOriginGivenAs::EntityOriginObject)
			{
				ServerProbe->SetOriginObject(verse::FExecutionContext::GetActiveContext(), Target, Origin);
			}
			else
			{
				ServerProbe->SetOriginEntity(verse::FExecutionContext::GetActiveContext(), Target, Origin);
			}
		});
	}

	// Whether the client's target follows ClientOriginEntity through what GivenAs replicates as:
	// the entity_origin object itself, or the proxy of an entity.
	bool FollowsOnClient(const verse::transform_component* ClientTarget, const verse::entity* ClientOriginEntity, EOriginGivenAs GivenAs) const
	{
		const bool bThroughObject = Cast<verse::entity_origin>(UE::FTransformResimulationUtils::GetOriginProxy(*ClientTarget)) != nullptr;
		return verse::transform_component::GetOriginParentEntity(ClientTarget->GetEntity()) == ClientOriginEntity && bThroughObject == (GivenAs == EOriginGivenAs::EntityOriginObject);
	}

	// The server gives the read target an origin it keeps past the cull distance, and moves that origin:
	// the origin proxy reaches the client with no entity, and the target reads the fallback transform the server publishes with it.
	// The read is let through, and the client is left with the read tracked and a ring filled behind it.
	// OutServerFarOrigin is that origin, OutReplicatedProxy the proxy replication left on the client's target.
	// False, the error added, when the client did not get there in time.
	bool GiveReadTargetAnOriginOutOfRange(verse::entity*& OutServerFarOrigin, const UObject*& OutReplicatedProxy)
	{
		using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
		Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
		OutServerFarOrigin = nullptr;
		OutReplicatedProxy = nullptr;
		{
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			// Whole before it joins the scene, so its replication starts with the transform in place and filters it by where it stands:
			// an entity given its transform after its replication component stays relevant everywhere.
			verse::entity* Built = FEntityAutomationAccess::ConstructEntity<verse::entity>(ServerProbeEntity);
			verse::transform_component* BuiltTransform = Built != nullptr ? Built->CreateComponentNative<verse::transform_component>() : nullptr;
			if (BuiltTransform != nullptr)
			{
				Built->GetOrCreateComponentByType<verse::replication_component>();
				if (FEntityAutomationAccess::AddEntity(ServerProbeEntity, Built))
				{
					BuiltTransform->SetLocalFTransform(FTransform(FVector(OriginOutOfRangeX, 0.0, 0.0)));
					OutServerFarOrigin = Built;
				}
			}
		}
		if (!TestNotNull(TEXT("the origin past the cull distance"), OutServerFarOrigin))
		{
			return false;
		}
		// The local is set again after the origin is given.
		// It is at the Y the probe finds the target by, and as far back along X as the origin stands forward.
		GiveOriginOnServer(ServerRead, OutServerFarOrigin, EOriginGivenAs::Entity);
		ServerRead->GetComponentByType<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(-OriginOutOfRangeX, ReadY, 0.0)));
		const auto ProxyWithoutEntity = [this]() -> const UObject*
		{
			const verse::origin_proxy* Proxy = Cast<verse::origin_proxy>(UE::FTransformResimulationUtils::GetOriginProxy(*ClientRead));
			return (Proxy != nullptr && Proxy->GetEntity() == nullptr) ? Proxy : nullptr;
		};
		verse::entity* ServerFarOrigin = OutServerFarOrigin;
		const bool bProxyLanded = TickUntilWithin([this, &ProxyWithoutEntity, ServerFarOrigin]()
		{
			return ProxyWithoutEntity() != nullptr && !Fixture.TestWorld->DoesReplicatedObjectExistOnClient(ServerFarOrigin, Fixture.ClientId);
		}, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("the client's target got an origin proxy with no entity, the client holding no copy of the origin past the cull distance, within %.0f s"), MaxSetupSeconds), bProxyLanded))
		{
			return false;
		}
		OutReplicatedProxy = ProxyWithoutEntity();
		StartMoving(OutServerFarOrigin, nullptr);
		CorrectionSecondsBackOverride = OriginChangeCorrectionSecondsBack;
		// The read's registration, a ring filled behind it and the fallback on its way, the origin moving all along.
		ObserveForSeconds(RegistrationSeconds + OriginChangeCorrectionSecondsBack);
		return true;
	}

	// From here on, at the start of every replayed run of the client's handler:
	// the proxy the read target composes over where it is not ReplicatedProxy,
	// and whether the run opens a resimulation, the first replayed run after a forward one or a frame behind the replayed run before it.
	void WatchReadTargetOriginProxyInResims(const UObject* ReplicatedProxy)
	{
		ResimulatedOriginProxies.Reset();
		ResimulatedOriginProxiesInTargetEntity = 0;
		ResimulatedRunsWithoutReplicatedProxy = 0;
		ObservedResimulations = 0;
		ClientProbe->OnRunBegin = [this, ReplicatedProxy](uint64 Frame, bool bResimulating)
		{
			if (bResimulating)
			{
				ObservedResimulations += (!bPreviousRunResimulating || Frame < LastObservedResimulatedFrame) ? 1 : 0;
				LastObservedResimulatedFrame = Frame;
				const UObject* InPlace = UE::FTransformResimulationUtils::GetOriginProxy(*ClientRead);
				ResimulatedRunsWithoutReplicatedProxy += InPlace != ReplicatedProxy ? 1 : 0;
				if (InPlace != nullptr && InPlace != ReplicatedProxy && !ResimulatedOriginProxies.Contains(FObjectKey(InPlace)))
				{
					ResimulatedOriginProxies.Add(FObjectKey(InPlace));
					ResimulatedOriginProxiesInTargetEntity += InPlace->IsIn(ClientRead->GetEntity()) ? 1 : 0;
				}
			}
			bPreviousRunResimulating = bResimulating;
		};
	}

	// The server switches ServerTarget's origin to the other origin, given as GivenAs, keeping the target's global,
	// and the client must follow through what replicates of it.
	// OutSwitchX is the server global X the switch left the target at.
	// False, the error added, when the client did not follow in time.
	bool SwitchOriginToOther(verse::entity* ServerTarget, const verse::transform_component* ClientTarget, EOriginGivenAs GivenAs, double& OutSwitchX)
	{
		GiveOriginOnServer(ServerTarget, ServerOtherOrigin, GivenAs);
		OutSwitchX = UE::SceneGraphAPI::GetGlobalFTransform(ServerTarget).GetLocation().X;
		const bool bSwitched = ObserveUntilWithin([this, ClientTarget, GivenAs]()
		{
			return FollowsOnClient(ClientTarget, ClientOtherOrigin->GetEntity(), GivenAs);
		}, MaxSetupSeconds);
		return TestTrue(FString::Printf(TEXT("the client's target follows the other origin within %.0f s of the switch\n%s"), MaxSetupSeconds, *ClientProbe->Dump()), bSwitched);
	}

	// The origin entity moves and the handler reads the origin read target, which follows it.
	// The server jumps the origin ahead, then switches the target to the other origin, which stands still far along X, keeping the target's global.
	// Both origins are given as GivenAs, and the late corrections rewind the client behind the switch.
	// The frames before it must read the target under the origin of that time, where the server had that origin:
	// a jump ahead of the forward run at the frames the jump had not reached the client by.
	// The frames from the switch on read it under the new origin:
	// a local read over the wrong origin lands thousands of units away, on one side or the other.
	void RewindAcrossOriginSwitch(EOriginGivenAs GivenAs)
	{
		if (!SetUpWorlds(EProbeWorlds::None) || !CreateOtherOrigin(UE::CadenceSceneGraphTests::PredictedTransformTargets::OriginY))
		{
			return;
		}
		Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
		// The setup gave the target its origin as the entity itself.
		// Where the test asks for an object, the same entity is given again as one, at the same place, so nothing moves.
		if (GivenAs == EOriginGivenAs::EntityOriginObject)
		{
			GiveOriginOnServer(ServerOriginRead, ServerOrigin, GivenAs);
			ServerOriginRead->GetComponentByType<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(0.0, UE::CadenceSceneGraphTests::PredictedTransformTargets::OriginReadY, 0.0)));
			const bool bGiven = TickUntilWithin([this, GivenAs]() { return FollowsOnClient(ClientOriginRead, ClientOrigin->GetEntity(), GivenAs); }, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client's target follows its origin through an entity_origin object within %.0f s"), MaxSetupSeconds), bGiven))
			{
				return;
			}
		}
		ExposeOriginRead();
		const double StartX = UE::SceneGraphAPI::GetGlobalFTransform(ServerOriginRead).GetLocation().X;
		StartMoving(ServerOrigin, ClientOrigin);
		ObserveForSeconds(RegistrationSeconds);
		// The mover is placed from its start, so moving the start is the jump.
		Mover.StartX += OriginJumpX;
		ObserveForSeconds(OriginJumpSecondsBeforeSwitch);
		CorrectionSecondsBackOverride = OriginChangeCorrectionSecondsBack;
		double SwitchX = 0.0;
		if (!SwitchOriginToOther(ServerOriginRead, ClientOriginRead, GivenAs, SwitchX))
		{
			return;
		}
		const int32 From = ClientProbe->Accesses.Num();
		ObserveForSeconds(ObservationSeconds);
		CheckAccessesAcrossSwitch(EPredictedTransformTarget::OriginRead, From, StartX, SwitchX, OriginJumpX);
	}

	// The X the client probe's forward run read or wrote Target at, per frame.
	TMap<uint64, double> ForwardXByFrame(EPredictedTransformTarget Target) const
	{
		TMap<uint64, double> ForwardX;
		for (const FPredictedTransformAccess& Access : ClientProbe->Accesses)
		{
			if (Access.Target == Target && !Access.bResimulating)
			{
				ForwardX.Add(Access.Frame, Access.X);
			}
		}
		return ForwardX;
	}

	// The client probe's replayed reads of Target from access index From on,
	// after a switch that left the target at SwitchX, the target having started at StartX under the origin it followed before.
	// A replay that reaches behind the switch reads the frames before it under the origin of that time,
	// between where the target started and where the switch left it.
	// It follows that origin where the server had it, which the forward run of a frame saw late:
	// never behind that run, and JumpX ahead of it at the frames the server's jump had not reached the client by.
	// A frame read with the old local over the new origin lands near OtherOriginX, far past the head.
	// A frame read with the new local over the old origin lands as far below where the target started.
	// At least one replay must have reached behind the switch for the expectations to mean anything.
	void CheckAccessesAcrossSwitch(EPredictedTransformTarget Target, int32 From, double StartX, double SwitchX, double JumpX)
	{
		const double Tolerance = ServerSpeedX * ToleranceSeconds;
		const TMap<uint64, double> ForwardX = ForwardXByFrame(Target);
		TOptional<double> LastForwardX;
		int32 Resimulated = 0;
		int32 BehindSwitch = 0;
		int32 BehindForward = 0;
		int32 JumpAhead = 0;
		int32 PastHead = 0;
		int32 BelowStart = 0;
		FString Summary;
		FString BehindForwardSummary;
		for (int32 Index = From; Index < ClientProbe->Accesses.Num(); ++Index)
		{
			const FPredictedTransformAccess& Access = ClientProbe->Accesses[Index];
			if (Access.Target != Target)
			{
				continue;
			}
			if (!Access.bResimulating)
			{
				LastForwardX = Access.X;
				continue;
			}
			if (!LastForwardX.IsSet())
			{
				continue;
			}
			++Resimulated;
			const bool bBehindSwitch = Access.X < SwitchX - Tolerance;
			BehindSwitch += bBehindSwitch ? 1 : 0;
			// The forward run read a frame behind the switch under the origin of that time too, where the client had it then.
			const double* Forward = bBehindSwitch ? ForwardX.Find(Access.Frame) : nullptr;
			if (Forward != nullptr)
			{
				JumpAhead += Access.X >= *Forward + JumpX - Tolerance ? 1 : 0;
				if (Access.X < *Forward - Tolerance)
				{
					++BehindForward;
					if (BehindForward <= 6)
					{
						BehindForwardSummary += FString::Printf(TEXT(" [frame %llu: replayed %.1f, forward %.1f]"), (unsigned long long)Access.Frame, Access.X, *Forward);
					}
				}
			}
			const bool bPastHead = Access.X > LastForwardX.GetValue() + Tolerance;
			const bool bBelowStart = Access.X < StartX - Tolerance;
			PastHead += bPastHead ? 1 : 0;
			BelowStart += bBelowStart ? 1 : 0;
			if ((bPastHead || bBelowStart) && PastHead + BelowStart <= 6)
			{
				Summary += FString::Printf(TEXT(" [frame %llu: replayed %.1f, head %.1f]"), (unsigned long long)Access.Frame, Access.X, LastForwardX.GetValue());
			}
		}
		AddInfo(FString::Printf(TEXT("%d replayed reads in %.1f s after the switch left the target at %.1f, started at %.1f: %d behind the switch, %d of them behind the forward read of their frame and %d a jump of %.0f ahead of it, %d past the head, %d below the start%s%s"),
			Resimulated, ObservationSeconds, SwitchX, StartX, BehindSwitch, BehindForward, JumpAhead, JumpX, PastHead, BelowStart, *Summary, *BehindForwardSummary));
		TestTrue(FString::Printf(TEXT("at least one replay reached behind the switch within %.1f s\n%s"), ObservationSeconds, *ClientProbe->Dump()), BehindSwitch >= 1);
		TestEqual(FString::Printf(TEXT("no replayed read behind the switch is behind the forward read of its frame (within %.0f units), the old origin where the server had it: %d of %d are%s\n%s"), Tolerance, BehindForward, BehindSwitch, *BehindForwardSummary, *ClientProbe->Dump()), BehindForward, 0);
		TestTrue(FString::Printf(TEXT("at least one replayed read behind the switch is the server's jump of %.0f units ahead of the forward read of its frame, which the jump had not reached (within %.0f units): %d of %d are\n%s"), JumpX, Tolerance, JumpAhead, BehindSwitch, *ClientProbe->Dump()), JumpAhead >= 1);
		TestEqual(FString::Printf(TEXT("no replayed read runs past the head (within %.0f units), the old local over the new origin: %d did%s\n%s"), Tolerance, PastHead, *Summary, *ClientProbe->Dump()), PastHead, 0);
		TestEqual(FString::Printf(TEXT("no replayed read falls below where the target started (within %.0f units), the new local over the old origin: %d did%s\n%s"), Tolerance, BelowStart, *Summary, *ClientProbe->Dump()), BelowStart, 0);
	}

	// The client probe's replayed reads of Target from access index From on, each against the forward read of its own frame:
	// a replay must find the target where the forward run found it, give or take what a frame moves.
	// At least one replay must have reached behind ReachedFrame for the expectation to mean anything:
	// the client frame from which what the target followed was gone or another thing, or the one the test began observing at.
	void CheckResimulatedReadsMatchForward(EPredictedTransformTarget Target, int32 From, uint64 ReachedFrame)
	{
		const double Tolerance = ServerSpeedX * ToleranceSeconds;
		const TMap<uint64, double> ForwardX = ForwardXByFrame(Target);
		int32 Resimulated = 0;
		int32 BehindReached = 0;
		int32 Off = 0;
		FString Summary;
		for (int32 Index = From; Index < ClientProbe->Accesses.Num(); ++Index)
		{
			const FPredictedTransformAccess& Access = ClientProbe->Accesses[Index];
			const double* Forward = (Access.Target == Target && Access.bResimulating) ? ForwardX.Find(Access.Frame) : nullptr;
			if (Forward == nullptr)
			{
				continue;
			}
			++Resimulated;
			BehindReached += Access.Frame < ReachedFrame ? 1 : 0;
			if (!FMath::IsNearlyEqual(Access.X, *Forward, Tolerance))
			{
				++Off;
				if (Off <= 6)
				{
					Summary += FString::Printf(TEXT(" [frame %llu: replayed %.1f, forward %.1f]"), (unsigned long long)Access.Frame, Access.X, *Forward);
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%d replayed reads in %.1f s: %d of frames before frame %llu, %d off the forward read of their frame%s"),
			Resimulated, ObservationSeconds, BehindReached, (unsigned long long)ReachedFrame, Off, *Summary));
		TestTrue(FString::Printf(TEXT("at least one replay reached behind frame %llu within %.1f s\n%s"), (unsigned long long)ReachedFrame, ObservationSeconds, *ClientProbe->Dump()), BehindReached >= 1);
		TestEqual(FString::Printf(TEXT("every replayed read is within %.0f units of the forward read of its frame: %d of %d are off%s\n%s"), Tolerance, Off, Resimulated, *Summary, *ClientProbe->Dump()), Off, 0);
	}

	// Gives ClientTransform's entity an actor as its origin, on the client copy alone, as a client's own code would:
	// the world settings, an actor at the world's own place, so nothing moves.
	void GiveActorOriginOnClient(verse::transform_component* ClientTransform)
	{
		CallOn(Fixture.ClientContext.World, [this, ClientTransform]()
		{
			verse::entity* Entity = ClientTransform->GetEntity();
			verse::actor_origin* Origin = NewObject<verse::actor_origin>(Entity, NAME_None, RF_Transient);
			Origin->SetActorNative(TNonNullPtr<AActor>(Fixture.ClientContext.World->GetWorldSettings()));
			UE::SceneGraphAPI::SetTransformOrigin(Entity, TInterfaceInstance<verse::origin>{ Origin });
		});
	}

	// The client handler's accesses of Target so far, forward and replayed.
	int32 CountClientAccesses(EPredictedTransformTarget Target) const
	{
		return ClientProbe->CountAccesses(Target, /*bResimulating*/ false) + ClientProbe->CountAccesses(Target, /*bResimulating*/ true);
	}

	// The client handler's forward runs on Target from access From on, each compared with the forward run before it:
	// how many did not step by SpeedPerSecond times the delta time they were handed, within Tolerance.
	// OutSteps counts the runs compared, OutSummary describes the first few that were off.
	int32 CountForwardStepsOff(EPredictedTransformTarget Target, int32 From, double SpeedPerSecond, double Tolerance, int32& OutSteps, FString& OutSummary) const
	{
		OutSteps = 0;
		OutSummary.Reset();
		int32 Off = 0;
		TOptional<double> Previous;
		for (int32 Index = From; Index < ClientProbe->Accesses.Num(); ++Index)
		{
			const FPredictedTransformAccess& Access = ClientProbe->Accesses[Index];
			if (Access.Target != Target || Access.bResimulating)
			{
				continue;
			}
			if (Previous.IsSet())
			{
				++OutSteps;
				const double Step = Access.X - Previous.GetValue();
				const double Expected = SpeedPerSecond * Access.DeltaTime;
				if (!FMath::IsNearlyEqual(Step, Expected, Tolerance))
				{
					++Off;
					if (Off <= 6)
					{
						OutSummary += FString::Printf(TEXT(" [frame %llu: stepped %.4f, expected %.4f for %.4f s]"), static_cast<unsigned long long>(Access.Frame), Step, Expected, Access.DeltaTime);
					}
				}
			}
			Previous = Access.X;
		}
		return Off;
	}

	// What a spec that lets the client's prediction add the missing transform component starts with:
	// the add policy at 0, the ring given time to fill, so a late correction reaches behind the add,
	// and the place every rewind puts the added component at recorded from here on.
	void PrepareClientForPredictedAdd()
	{
		Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformAdd"), 0);
		TickForSeconds(RegistrationSeconds);
		// At the start of every client run of the probe, before it writes anything:
		// a rewind shows as the first resimulated run after forward ones, the added component where the rewind put it.
		ClientProbe->OnRunBegin = [this](uint64 Frame, bool bResimulating)
		{
			const verse::transform_component* Added = (bResimulating && !bPreviousRunResimulating && ClientNoTransform != nullptr) ? ClientNoTransform->GetComponentByType<verse::transform_component>() : nullptr;
			if (Added != nullptr)
			{
				AddedTransformRewinds.Add(FAddedTransformRewind{ Frame, Added->GetLocalFTransformUntracked().GetLocation().X });
			}
			bPreviousRunResimulating = bResimulating;
		};
	}

	// The client's handler alone is handed the child without a transform component, so the server never adds one,
	// and its first write adds the component.
	// OutAdded is the component the write added, OutAddFrame the earliest client frame the handler wrote the child in.
	// False, the error added, when the write did not come about.
	bool AddTransformByClientPrediction(const verse::transform_component*& OutAdded, uint64& OutAddFrame)
	{
		PrepareClientForPredictedAdd();
		ClientProbe->bNoTransformTargetExposed = true;
		const bool bClientWrote = TickUntilWithin([this]() { return ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ false) > 0; }, RegistrationSeconds);
		if (!TestTrue(FString::Printf(TEXT("the client's handler wrote the target within %.1f s of exposing it\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bClientWrote))
		{
			return false;
		}
		OutAdded = ClientNoTransform->GetComponentByType<verse::transform_component>();
		if (!TestNotNull(TEXT("the client's write gave its entity a transform component"), OutAdded))
		{
			return false;
		}
		OutAddFrame = TNumericLimits<uint64>::Max();
		for (const FPredictedTransformAccess& Access : ClientProbe->Accesses)
		{
			if (Access.Target == EPredictedTransformTarget::NoTransformWrite)
			{
				OutAddFrame = FMath::Min(OutAddFrame, Access.Frame);
			}
		}
		return true;
	}

	// Waits for a rewind recorded from index From on that began at or before Frame: the first one, or null.
	// The rewinds seen so far go to the log.
	const FAddedTransformRewind* WaitForRewindAtOrBefore(int32 From, uint64 Frame)
	{
		auto FirstRewind = [this, From, Frame]() -> const FAddedTransformRewind*
		{
			for (int32 Index = From; Index < AddedTransformRewinds.Num(); ++Index)
			{
				if (AddedTransformRewinds[Index].Frame <= Frame)
				{
					return &AddedTransformRewinds[Index];
				}
			}
			return nullptr;
		};
		TickUntilWithin([&FirstRewind]() { return FirstRewind() != nullptr; }, RegistrationSeconds);
		FString Rewinds;
		for (const FAddedTransformRewind& Seen : AddedTransformRewinds)
		{
			Rewinds += FString::Printf(TEXT(" [frame %llu: X %.1f]"), (unsigned long long)Seen.Frame, Seen.X);
		}
		AddInfo(FString::Printf(TEXT("a rewind at or before frame %llu was waited for; %d rewinds since found the added component, %d of them before the late correction:%s"), (unsigned long long)Frame, AddedTransformRewinds.Num(), From, *Rewinds));
		return FirstRewind();
	}

	// Hands the client a late correction, which makes it resimulate from CorrectionSecondsBack behind the head,
	// and waits for that rewind: the first one recorded from now on that began at or before AddFrame, or null.
	const FAddedTransformRewind* RewindToBeforeAdd(uint64 AddFrame)
	{
		const int32 From = AddedTransformRewinds.Num();
		CorrectPredictedVarsSecondsBehindHead(ClientProbe, CorrectionSecondsBack);
		return WaitForRewindAtOrBefore(From, AddFrame);
	}

	// The client's prediction adds the component first, then the server's write adds its own, which replicates.
	// Both handlers stop writing once the server's component exists, so a later move is the spec's own.
	// OutClientAdded is the component the client's write added, OutServerTransform the server's.
	// False, the error added, when a write or the replication did not come about.
	bool AddTransformOnClientThenServer(const verse::transform_component*& OutClientAdded, verse::transform_component*& OutServerTransform)
	{
		uint64 AddFrame = 0;
		if (!AddTransformByClientPrediction(OutClientAdded, AddFrame))
		{
			return false;
		}
		// Handed to the server's handler as well: its next run writes the child, and that write adds the server's component.
		ServerProbe->bNoTransformTargetExposed = true;
		const bool bServerWrote = TickUntilWithin([this]() { return ServerNoTransform->GetComponentByType<verse::transform_component>() != nullptr; }, RegistrationSeconds);
		if (!TestTrue(FString::Printf(TEXT("the server's write gave its entity a transform component within %.1f s of exposing the target\n%s"), RegistrationSeconds, *ServerProbe->Dump()), bServerWrote))
		{
			return false;
		}
		ServerProbe->bNoTransformTargetExposed = false;
		ClientProbe->bNoTransformTargetExposed = false;
		OutServerTransform = ServerNoTransform->GetComponentByType<verse::transform_component>();
		verse::transform_component* ServerTransform = OutServerTransform;
		const bool bReplicated = TickUntilWithin([this, ServerTransform]() { return Fixture.TestWorld->FindReplicatedObjectOnClient(ServerTransform, Fixture.ClientId) != nullptr; }, RegistrationSeconds);
		return TestTrue(FString::Printf(TEXT("the server's transform component replicated to the client within %.1f s"), RegistrationSeconds), bReplicated);
	}

	// The server moves its component by ServerNudgeX on its own: nothing predicted on the client knows of the move,
	// only the server's state carries it.
	// Whether the client's component came within NudgeTolerance of it within ObservationSeconds.
	bool NudgeOnServerAndFollowOnClient(verse::transform_component* ServerTransform, const verse::transform_component* ClientTransform)
	{
		FTransform Nudged = ServerTransform->GetLocalFTransform();
		Nudged.AddToTranslation(FVector(ServerNudgeX, 0.0, 0.0));
		ServerTransform->SetLocalFTransform(Nudged);
		return TickUntilWithin([ServerTransform, ClientTransform]()
		{
			return FMath::Abs(ClientTransform->GetLocalFTransformUntracked().GetLocation().X - ServerTransform->GetLocalFTransform().GetLocation().X) <= NudgeTolerance;
		}, ObservationSeconds);
	}

	// Queues a resim for Transform one frame below the restorable history, then makes the frame flow's own age-out call:
	// the state cache corrects the source at the head from its last real state, the correction a timeout applies.
	// False, the error added, when the queued resim was not taken off as too old.
	bool CorrectFromLastRealState(verse::transform_component* Transform)
	{
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		if (!TestNotNull(TEXT("the client's state cache"), StateCache))
		{
			return false;
		}
		const uint64 LiveFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1;
		const uint64 OldestRestorable = StateCache->GetOldestRestorableFrame(LiveFrame);
		if (!TestTrue(TEXT("the client's history starts past frame 0, so a frame lies below it"), OldestRestorable > 0))
		{
			return false;
		}
		FCadenceGTResimTarget TooOld;
		TooOld.Object = Transform;
		TooOld.LocalFrame = OldestRestorable - 1;
		StateCache->RequeuePendingGTResims(MakeArrayView(&TooOld, 1));
		AddExpectedMessagePlain(TEXT("the oldest the state rings can restore"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
		return TestTrue(TEXT("the queued resim lies below the history and is taken off the queue"), StateCache->AgeOutPendingGTResims(OldestRestorable, LiveFrame) >= 1);
	}

	void TearDownWorlds()
	{
		if (ClientProbe != nullptr)
		{
			ClientProbe->OnRunBegin = nullptr;
		}
		ServerProbeEntity = nullptr;
		ClientProbe = nullptr;
		ServerRead = nullptr;
		ServerWrite = nullptr;
		ServerUnreplicatedWrite = nullptr;
		ServerDescendantParent = nullptr;
		ServerDescendant = nullptr;
		ClientRead = nullptr;
		ClientWrite = nullptr;
		ClientUnreplicatedWrite = nullptr;
		ClientDescendantParent = nullptr;
		ClientDescendant = nullptr;
		ServerLateRead = nullptr;
		ClientLateRead = nullptr;
		ServerProbe = nullptr;
		ServerOriginRead = nullptr;
		ServerOrigin = nullptr;
		ClientOriginRead = nullptr;
		ClientOrigin = nullptr;
		ServerOneShotWrite = nullptr;
		ClientOneShotWrite = nullptr;
		ServerNoTransform = nullptr;
		ClientNoTransform = nullptr;
		ServerOriginWrite = nullptr;
		ClientOriginWrite = nullptr;
		ServerIdentityOrigin = nullptr;
		ClientIdentityOrigin = nullptr;
		ServerScaleWrite = nullptr;
		ClientScaleWrite = nullptr;
		ServerOtherOrigin = nullptr;
		ClientOtherOrigin = nullptr;
		CorrectionSecondsBackOverride.Reset();
		if (ResimReportHandle.IsValid())
		{
			UE::Cadence::Reports::OnResim().Remove(ResimReportHandle);
			ResimReportHandle.Reset();
		}
		if (CorrectionReportHandle.IsValid())
		{
			UE::Cadence::Reports::OnCorrection().Remove(CorrectionReportHandle);
			CorrectionReportHandle.Reset();
		}
		Mover = FServerMover();
		LocalMover = FLocalMover();
		TearDownFixture(SetupNetTests);
	}

END_DEFINE_CADENCE_SPEC(FPredictedTransformAccessTests)

void FPredictedTransformAccessTests::Define()
{
	AfterEach([this]()
	{
		TearDownWorlds();
	});

	DefineForEachCadenceMode([this]()
	{
		It("read registers the entity", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			const bool bTracked = TickUntilWithin([this]() { return IsTrackedOnClient(ClientRead); }, RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("the client tracks the read target within %.1f s of the first predicted read\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bTracked);
		});

		It("write registers the entity", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::WriteTargets))
			{
				return;
			}
			const bool bTracked = TickUntilWithin([this]() { return IsTrackedOnClient(ClientWrite) && IsTrackedOnClient(ClientUnreplicatedWrite); }, RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("the client tracks both write targets within %.1f s of the first predicted write (replicated %s, unreplicated %s)\n%s"), RegistrationSeconds,
				IsTrackedOnClient(ClientWrite) ? TEXT("tracked") : TEXT("untracked"), IsTrackedOnClient(ClientUnreplicatedWrite) ? TEXT("tracked") : TEXT("untracked"), *ClientProbe->Dump()), bTracked);
		});

		// The handler moves the write target through a C++ native, read and write both through the Scene Graph API,
		// so nothing passes through the Verse extensions: a write on behalf of <predicts> code registers the target all the same.
		It("native write registers the entity", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::WriteTargets | EProbeWorlds::NativeWrites))
			{
				return;
			}
			const int32 NativeWrites = ClientProbe->CountAccesses(EPredictedTransformTarget::NativeWrite, /*bResimulating*/ false);
			TestTrue(FString::Printf(TEXT("the client wrote the target natively: %d native writes\n%s"), NativeWrites, *ClientProbe->Dump()), NativeWrites > 0);
			const bool bTracked = TickUntilWithin([this]() { return IsTrackedOnClient(ClientWrite); }, RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("the client tracks the write target within %.1f s of the first native predicted write\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bTracked);
		});

		// The server's run adds the component and writes it, as any write does.
		// Under TransformAdd 4 a client prediction adds no component:
		// the client refuses with a runtime error and keeps the component replication brings.
		// Only the client's first run after the exposure gets the target: once replication brings the server's component,
		// a later run's write would be one the policy lets through.
		It("predicted write adds no transform component", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformTarget))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformAdd"), 4);
			AddExpectedError(TEXT("can't add a transform component"), EAutomationExpectedErrorFlags::Contains, 0);
			const int32 ClientReadsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true);
			ClientProbe->OnRunBegin = [this, Runs = 0](uint64, bool) mutable
			{
				if (++Runs > 1) //-V547
				{
					ClientProbe->bNoTransformTargetExposed = false;
				}
			};
			ServerProbe->bNoTransformTargetExposed = true;
			ClientProbe->bNoTransformTargetExposed = true;
			const bool bServerWrote = TickUntilWithin([this]() { return ServerNoTransform->GetComponentByType<verse::transform_component>() != nullptr; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the server's write gave its entity a transform component within %.1f s of exposing the target\n%s"), RegistrationSeconds, *ServerProbe->Dump()), bServerWrote))
			{
				return;
			}
			verse::transform_component* ServerTransform = ServerNoTransform->GetComponentByType<verse::transform_component>();
			const double ServerX = ServerTransform->GetGlobalFTransform().GetLocation().X;
			TestTrue(FString::Printf(TEXT("the server's write landed: the entity sits at X %.0f, got %.1f"), NoTransformWriteX, ServerX), FMath::IsNearlyEqual(ServerX, NoTransformWriteX, 1.0));

			// Replication brings the server's component to the client, which must not have one of its own already.
			const bool bReplicated = TickUntilWithin([this, ServerTransform]() { return Fixture.TestWorld->FindReplicatedObjectOnClient(ServerTransform, Fixture.ClientId) != nullptr; }, RegistrationSeconds);
			verse::transform_component* ReplicatedTransform = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerTransform, Fixture.ClientId);
			verse::transform_component* ClientTransform = ClientNoTransform->GetComponentByType<verse::transform_component>();
			TestTrue(FString::Printf(TEXT("the server's transform component replicated to the client within %.1f s"), RegistrationSeconds), bReplicated);
			TestTrue(TEXT("the client entity's transform component is the replicated one, not one its prediction added"), ClientTransform != nullptr && ClientTransform == ReplicatedTransform);
			const int32 ClientWrites = ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ true);
			TestEqual(FString::Printf(TEXT("the client recorded no write to the target, its run unwound by the runtime error: %d recorded\n%s"), ClientWrites, *ClientProbe->Dump()), ClientWrites, 0);
			const int32 ClientReads = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true) - ClientReadsBefore;
			TestTrue(FString::Printf(TEXT("the client kept running its handler after the target was exposed: %d runs\n%s"), ClientReads, *ClientProbe->Dump()), ClientReads > 1);
		});

		// Under TransformAdd 0 the client's write adds the component, as the server's does.
		// That write is the component's first predicted one, made before the component is in its entity,
		// so the add registers it once it is: the replay must restore what the prediction created.
		It("predicted write adds a tracked transform component under policy 0", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformTarget))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformAdd"), 0);
			ServerProbe->bNoTransformTargetExposed = true;
			ClientProbe->bNoTransformTargetExposed = true;
			const bool bClientWrote = TickUntilWithin([this]() { return ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ false) > 0; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client's handler wrote the target within %.1f s of exposing it\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bClientWrote))
			{
				return;
			}
			const verse::transform_component* ClientTransform = ClientNoTransform->GetComponentByType<verse::transform_component>();
			if (!TestNotNull(TEXT("the client's write gave its entity a transform component"), ClientTransform))
			{
				return;
			}
			const double ClientX = ClientTransform->GetGlobalFTransform().GetLocation().X;
			TestTrue(FString::Printf(TEXT("the client's write landed: the entity sits at X %.0f, got %.1f"), NoTransformWriteX, ClientX), FMath::IsNearlyEqual(ClientX, NoTransformWriteX, 1.0));
			const bool bTracked = TickUntilWithin([this, ClientTransform]() { return IsTrackedOnClient(ClientTransform); }, RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("the client tracks the component its write added within %.1f s\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bTracked);
		});

		// The client alone predicts the add, so no server component replicates in to stand in for the prediction's own.
		// Until the add the entity stood at an identity local, which is what a rewind to before the add puts back,
		// the component left in its entity.
		// The handler goes on writing, so the replay makes the write again and the entity ends where the prediction put it.
		It("replay repeats a predicted add", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformTarget))
			{
				return;
			}
			const verse::transform_component* Added = nullptr;
			uint64 AddFrame = 0;
			if (!AddTransformByClientPrediction(Added, AddFrame))
			{
				return;
			}
			const bool bTracked = TickUntilWithin([this, Added]() { return IsTrackedOnClient(Added); }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client tracks the component its write added within %.1f s\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bTracked))
			{
				return;
			}
			const int32 ResimulatedWritesBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ true);
			const FAddedTransformRewind* Rewind = RewindToBeforeAdd(AddFrame);
			if (Rewind == nullptr)
			{
				AddError(FString::Printf(TEXT("no resimulation rewound to the add's frame %llu or before within %.1f s of the late correction\n%s"), (unsigned long long)AddFrame, RegistrationSeconds, *ClientProbe->Dump()));
				return;
			}
			TestTrue(FString::Printf(TEXT("the rewind to frame %llu, before the add at frame %llu, put the entity back at an identity local: its first replayed run found it at X %.1f"), (unsigned long long)Rewind->Frame, (unsigned long long)AddFrame, Rewind->X),
				FMath::IsNearlyZero(Rewind->X, 1.0));
			const int32 ResimulatedWrites = ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ true) - ResimulatedWritesBefore;
			TestTrue(FString::Printf(TEXT("the replay made the write again: %d replayed writes\n%s"), ResimulatedWrites, *ClientProbe->Dump()), ResimulatedWrites > 0);
			const double ClientX = Added->GetLocalFTransformUntracked().GetLocation().X;
			TestTrue(FString::Printf(TEXT("the replay left the entity where the prediction put it, at X %.0f: got %.1f"), NoTransformWriteX, ClientX), FMath::IsNearlyEqual(ClientX, NoTransformWriteX, 1.0));
			TestTrue(TEXT("the entity still holds the one transform component the write added"), ClientNoTransform->GetComponentByType<verse::transform_component>() == Added);
		});

		// The same add, the target withdrawn right after the write, as when the state the handler wrote on is corrected:
		// the replay from before the add makes no write, so the rewind's identity local is what the entity ends at,
		// the component still in its entity, never removed.
		It("rewind takes back a predicted add", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformTarget))
			{
				return;
			}
			const verse::transform_component* Added = nullptr;
			uint64 AddFrame = 0;
			if (!AddTransformByClientPrediction(Added, AddFrame))
			{
				return;
			}
			// Read before another frame runs: under the variable frame a resimulation of the client's own
			// rewinds to before the add within a frame or two, and takes the withdrawn write back by itself.
			const double WrittenX = Added->GetLocalFTransformUntracked().GetLocation().X;
			TestTrue(FString::Printf(TEXT("the client's write landed: the entity sits at X %.0f, got %.1f"), NoTransformWriteX, WrittenX), FMath::IsNearlyEqual(WrittenX, NoTransformWriteX, 1.0));
			ClientProbe->bNoTransformTargetExposed = false;
			const bool bTracked = TickUntilWithin([this, Added]() { return IsTrackedOnClient(Added); }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client tracks the component its write added within %.1f s\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bTracked))
			{
				return;
			}

			// The ring itself: the capture the add frame started from holds the state the entity read as without a transform component.
			const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("the client's state cache"), StateCache);
			FCadenceSourceState BeforeAdd;
			if (TestTrue(FString::Printf(TEXT("the added component holds a slot at the capture at or before its add's frame %llu"), (unsigned long long)AddFrame), StateCache->ReadCapturedState(Added, StateCache->FreshFrameAtOrBefore(AddFrame), BeforeAdd)))
			{
				TestTrue(FString::Printf(TEXT("that slot holds an identity local; got X %s"), *BeforeAdd.Summary.X.ToString()),
					BeforeAdd.Summary.X.IsNearlyZero() && BeforeAdd.Summary.R.Equals(FQuat::Identity) && BeforeAdd.Summary.S.Equals(FVector::OneVector));
			}

			const int32 ResimulatedWritesBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ true);
			const FAddedTransformRewind* Rewind = RewindToBeforeAdd(AddFrame);
			if (Rewind == nullptr)
			{
				AddError(FString::Printf(TEXT("no resimulation rewound to the add's frame %llu or before within %.1f s of the late correction\n%s"), (unsigned long long)AddFrame, RegistrationSeconds, *ClientProbe->Dump()));
				return;
			}
			TestTrue(FString::Printf(TEXT("the rewind to frame %llu, before the add at frame %llu, put the entity back at an identity local: its first replayed run found it at X %.1f"), (unsigned long long)Rewind->Frame, (unsigned long long)AddFrame, Rewind->X),
				FMath::IsNearlyZero(Rewind->X, 1.0));
			const int32 ResimulatedWrites = ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ true) - ResimulatedWritesBefore;
			TestEqual(FString::Printf(TEXT("the replay made no write to the withdrawn target: %d replayed writes\n%s"), ResimulatedWrites, *ClientProbe->Dump()), ResimulatedWrites, 0);
			const double ClientX = Added->GetLocalFTransformUntracked().GetLocation().X;
			TestTrue(FString::Printf(TEXT("the replay left the entity at an identity local, the write taken back: got X %.1f"), ClientX), FMath::IsNearlyZero(ClientX, 1.0));
			TestTrue(TEXT("the entity still holds the one transform component the write added"), ClientNoTransform->GetComponentByType<verse::transform_component>() == Added);
		});

		// The client's prediction adds the component first, then the server's write adds its own and replicates it.
		// Replication binds the server's component to the one the prediction added,
		// so the entity keeps one transform component and the server's later states land on it.
		It("replication binds a predicted add", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformTarget))
			{
				return;
			}
			const verse::transform_component* ClientAdded = nullptr;
			verse::transform_component* ServerTransform = nullptr;
			if (!AddTransformOnClientThenServer(ClientAdded, ServerTransform))
			{
				return;
			}
			TestTrue(TEXT("the component replication delivers is the one the client's write added"), Fixture.TestWorld->FindReplicatedObjectOnClient(ServerTransform, Fixture.ClientId) == ClientAdded);
			TestTrue(TEXT("the client's entity holds that one transform component"), ClientNoTransform->GetComponentByType<verse::transform_component>() == ClientAdded);

			const bool bFollowed = NudgeOnServerAndFollowOnClient(ServerTransform, ClientAdded);
			TestTrue(FString::Printf(TEXT("the client's component followed the server's %.0f-unit move within %.1f s, to within %.0f units: client X %.1f, server X %.1f"), ServerNudgeX, ObservationSeconds, NudgeTolerance,
				ClientAdded->GetLocalFTransformUntracked().GetLocation().X, ServerTransform->GetLocalFTransform().GetLocation().X), bFollowed);
		});

		// The server never adds the component, so the last real state of the one the client's prediction added
		// is the identity local the entity stood at until the add.
		// A correction from the last real state, the one a timeout applies, puts the entity back there.
		It("timeout correction of a predicted add", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformTarget))
			{
				return;
			}
			const verse::transform_component* Added = nullptr;
			uint64 AddFrame = 0;
			if (!AddTransformByClientPrediction(Added, AddFrame))
			{
				return;
			}
			// The handler writes on for a while: the add is then older than any rewind the client makes of its own,
			// and every capture such a rewind reaches holds the written value.
			TickForSeconds(RegistrationSeconds);
			const double WrittenX = Added->GetLocalFTransformUntracked().GetLocation().X;
			if (!TestTrue(FString::Printf(TEXT("the entity sits where the prediction wrote it before the correction, at X %.0f: got %.1f"), NoTransformWriteX, WrittenX), FMath::IsNearlyEqual(WrittenX, NoTransformWriteX, 1.0)))
			{
				return;
			}
			if (!CorrectFromLastRealState(ClientNoTransform->GetComponentByType<verse::transform_component>()))
			{
				return;
			}
			// Withdrawn along with the correction, so the handler's next forward run does not write over it.
			ClientProbe->bNoTransformTargetExposed = false;
			const bool bAtIdentity = TickUntilWithin([Added]() { return FMath::IsNearlyZero(Added->GetLocalFTransformUntracked().GetLocation().X, 1.0); }, RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("the correction put the entity back at an identity local within %.1f s: got X %.1f"), RegistrationSeconds, Added->GetLocalFTransformUntracked().GetLocation().X), bAtIdentity);
			TickForSeconds(RegistrationSeconds);
			const double SettledX = Added->GetLocalFTransformUntracked().GetLocation().X;
			TestTrue(FString::Printf(TEXT("the entity stays at the identity local, nothing the client replays putting the write back: got X %.1f"), SettledX), FMath::IsNearlyZero(SettledX, 1.0));
			TestTrue(TEXT("the entity still holds the one transform component the write added"), ClientNoTransform->GetComponentByType<verse::transform_component>() == Added);
		});

		// Once the server has added its own component and moved it, the last real state is the server's.
		// The client then predicts another place for the entity, which the server never confirms:
		// the same correction brings the entity to the server's place, the identity the add started from forgotten.
		// The misprediction timeout is off, so no correction but the one the spec asks for moves the entity.
		It("server state replaces the add's identity", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformTarget))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.StateCache.MispredictTimeout.Enable"), 0);
			const verse::transform_component* ClientAdded = nullptr;
			verse::transform_component* ServerTransform = nullptr;
			if (!AddTransformOnClientThenServer(ClientAdded, ServerTransform))
			{
				return;
			}
			if (!TestTrue(FString::Printf(TEXT("the client's component followed the server's %.0f-unit move within %.1f s\n%s"), ServerNudgeX, ObservationSeconds, *ClientProbe->Dump()), NudgeOnServerAndFollowOnClient(ServerTransform, ClientAdded)))
			{
				return;
			}
			const double ServerX = ServerTransform->GetLocalFTransform().GetLocation().X;
			// The client's handler writes the entity again, long enough for every capture a rewind of the client's own reaches to hold its value.
			ClientProbe->bNoTransformTargetExposed = true;
			TickForSeconds(RegistrationSeconds);
			const double PredictedX = ClientAdded->GetLocalFTransformUntracked().GetLocation().X;
			if (!TestTrue(FString::Printf(TEXT("the client's prediction moved the entity away from the server's place before the correction, to X %.0f: got %.1f"), NoTransformWriteX, PredictedX), FMath::IsNearlyEqual(PredictedX, NoTransformWriteX, 1.0)))
			{
				return;
			}
			if (!CorrectFromLastRealState(ClientNoTransform->GetComponentByType<verse::transform_component>()))
			{
				return;
			}
			// Withdrawn along with the correction, so the handler's next forward run does not write over it.
			ClientProbe->bNoTransformTargetExposed = false;
			const bool bAtServerPlace = TickUntilWithin([ClientAdded, ServerX]() { return FMath::Abs(ClientAdded->GetLocalFTransformUntracked().GetLocation().X - ServerX) <= NudgeTolerance; }, RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("the correction brought the entity from X %.1f to the server's place, X %.1f, not to the identity local its add started from: got X %.1f"), PredictedX, ServerX, ClientAdded->GetLocalFTransformUntracked().GetLocation().X), bAtServerPlace);
		});

		// The client's prediction adds the component and goes on writing it, so the captures after the add hold the client's own place.
		// The test's code then adds the component on the server, outside any <predicts> call, at another place than the prediction put the entity,
		// replication binds it to the one the prediction added, the one object the client's entity holds throughout, and the client's handler stops.
		// A late correction at a frame where the client stood at its own place rewinds there, and the replay must end at the server's place:
		// a rewind to before the add would end at an identity local whatever the server sent.
		// The misprediction timeout is off, so only the server's state and the replays move the entity.
		It("server add outside prediction reuses the predicted component", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformTarget))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.StateCache.MispredictTimeout.Enable"), 0);
			const verse::transform_component* ClientAdded = nullptr;
			uint64 AddFrame = 0;
			if (!AddTransformByClientPrediction(ClientAdded, AddFrame))
			{
				return;
			}
			const bool bTracked = TickUntilWithin([this, ClientAdded]() { return IsTrackedOnClient(ClientAdded); }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client tracks the component its write added within %.1f s\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bTracked))
			{
				return;
			}
			// Deeper than a landing trails the head by: the server's state then lands in a frame after the add.
			TickForSeconds(CorrectionSecondsBack);
			auto ClientX = [ClientAdded]() { return ClientAdded->GetLocalFTransformUntracked().GetLocation().X; };
			const double PredictedX = ClientX();
			if (!TestTrue(FString::Printf(TEXT("the entity sits where the prediction wrote it before the server's add, at X %.0f: got %.1f"), NoTransformWriteX, PredictedX), FMath::IsNearlyEqual(PredictedX, NoTransformWriteX, 1.0)))
			{
				return;
			}

			// The server's own add: its handler is never handed this target.
			const double ServerX = NoTransformWriteX + ServerNudgeX;
			const FTransform ServerLocal(FVector(ServerX, 0.0, 0.0));
			verse::transform_component* ServerTransform = UE::SceneGraphAPI::AddTransformComponent(ServerNoTransform, &ServerLocal);
			ENTITY_TEST_NOT_NULL(TEXT("the transform component the test added on the server"), ServerTransform);
			const bool bReplicated = TickUntilWithin([this, ServerTransform]() { return Fixture.TestWorld->FindReplicatedObjectOnClient(ServerTransform, Fixture.ClientId) != nullptr; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the server's transform component replicated to the client within %.1f s"), RegistrationSeconds), bReplicated))
			{
				return;
			}
			TestTrue(TEXT("the component replication delivers is the one the client's write added"), Fixture.TestWorld->FindReplicatedObjectOnClient(ServerTransform, Fixture.ClientId) == ClientAdded);
			TestTrue(TEXT("the client's entity holds that one transform component"), ClientNoTransform->GetComponentByType<verse::transform_component>() == ClientAdded);
			// A few frames for the state that came with the component, then the client's prediction ends: its handler writes the target no more, forward or replayed.
			TickForSeconds(ToleranceSeconds);
			ClientProbe->bNoTransformTargetExposed = false;
			TestTrue(FString::Printf(TEXT("the client's handler, writing until now, left the entity at its own place, X %.0f: got %.1f"), PredictedX, ClientX()), FMath::IsNearlyEqual(ClientX(), PredictedX, 1.0));

			const uint64 OwnPlaceFrame = AddFrame + 2;
			const int32 RewindsBefore = AddedTransformRewinds.Num();
			CorrectPredictedVarsAtFrame(ClientProbe, OwnPlaceFrame);
			const FAddedTransformRewind* Rewind = WaitForRewindAtOrBefore(RewindsBefore, OwnPlaceFrame);
			if (Rewind == nullptr)
			{
				AddError(FString::Printf(TEXT("no resimulation rewound to frame %llu or before within %.1f s of the late correction\n%s"), (unsigned long long)OwnPlaceFrame, RegistrationSeconds, *ClientProbe->Dump()));
				return;
			}
			TestTrue(FString::Printf(TEXT("the rewind to frame %llu, after the add at frame %llu, put the entity back at the client's own place, X %.0f: its first replayed run found it at X %.1f"),
				(unsigned long long)Rewind->Frame, (unsigned long long)AddFrame, PredictedX, Rewind->X), FMath::IsNearlyEqual(Rewind->X, PredictedX, 1.0));
			TestTrue(FString::Printf(TEXT("the replay ended at the server's place, X %.0f: got X %.1f\n%s"), ServerX, ClientX(), *ClientProbe->Dump()), FMath::Abs(ClientX() - ServerX) <= NudgeTolerance);
			TickForSeconds(RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("the entity stays at the server's place, X %.0f, nothing the client replays putting its own back: got X %.1f"), ServerX, ClientX()), FMath::Abs(ClientX() - ServerX) <= NudgeTolerance);
			TestTrue(TEXT("the entity still holds the one transform component the write added"), ClientNoTransform->GetComponentByType<verse::transform_component>() == ClientAdded);
		});

		// The write that adds the component runs first inside a replay:
		// the handler is handed the child in replayed runs only, from a frame behind the head on,
		// as a handler writes an entity from the frame a correction tells it to.
		// That frame is deeper than the client rewinds of its own, so only the spec's late correction reaches it.
		// The add's frame is the replayed frame the write ran in, so the captures up to it hold the identity local,
		// and the ones after it, taken while the replay ran on writing, hold what the replay wrote.
		It("first replayed write adds the component", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformTarget))
			{
				return;
			}
			PrepareClientForPredictedAdd();
			const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("the client's state cache"), StateCache);
			const double WriteSecondsBack = 2.0 * CorrectionSecondsBack;
			const TOptional<uint64> WriteFromFrame = SlotSecondsBehindHead(*StateCache, Fixture.ClientContext.World, WriteSecondsBack);
			if (!TestTrue(FString::Printf(TEXT("the client holds a slot %.1f s behind its head"), WriteSecondsBack), WriteFromFrame.IsSet()))
			{
				return;
			}
			ClientProbe->NoTransformTargetInResimsFromFrame = WriteFromFrame;
			ClientProbe->bNoTransformTargetExposed = true;
			// One late correction that deep: the replay it starts is the first run in which the handler writes the child.
			CorrectPredictedVarsSecondsBehindHead(ClientProbe, WriteSecondsBack);
			const bool bResimWrote = TickUntilWithin([this]() { return ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ true) > 0; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("a replayed run of the client's handler wrote the target within %.1f s of the late correction\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bResimWrote))
			{
				return;
			}
			TestEqual(FString::Printf(TEXT("no forward run wrote the target\n%s"), *ClientProbe->Dump()), ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ false), 0);
			const verse::transform_component* Added = ClientNoTransform->GetComponentByType<verse::transform_component>();
			ENTITY_TEST_NOT_NULL(TEXT("the replayed write gave the entity a transform component"), Added);
			uint64 AddFrame = TNumericLimits<uint64>::Max();
			for (const FPredictedTransformAccess& Access : ClientProbe->Accesses)
			{
				if (Access.Target == EPredictedTransformTarget::NoTransformWrite)
				{
					AddFrame = FMath::Min(AddFrame, Access.Frame);
				}
			}
			const bool bTracked = TickUntilWithin([this, Added]() { return IsTrackedOnClient(Added); }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client tracks the component the replayed write added within %.1f s\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bTracked))
			{
				return;
			}

			// What the ring holds for the added component around its add, for the log: a capture's local X, or - where it has no slot.
			FString Slots;
			const uint64 Head = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
			for (uint64 Frame = (AddFrame > 3 ? AddFrame - 3 : 0); Frame <= Head + 1; ++Frame)
			{
				FCadenceSourceState Slot;
				if (StateCache->FreshFrameAtOrBefore(Frame) == Frame)
				{
					Slots += StateCache->ReadCapturedState(Added, Frame, Slot) ? FString::Printf(TEXT(" %llu:%.0f"), (unsigned long long)Frame, Slot.Summary.X.X) : FString::Printf(TEXT(" %llu:-"), (unsigned long long)Frame);
				}
			}
			AddInfo(FString::Printf(TEXT("the handler writes from frame %llu on in replayed runs; the add ran in replayed frame %llu, the head at %llu; the added component's captures:%s"), (unsigned long long)WriteFromFrame.GetValue(), (unsigned long long)AddFrame, (unsigned long long)Head, *Slots));

			FCadenceSourceState Captured;
			if (TestTrue(FString::Printf(TEXT("the added component holds a slot at the capture at or before the replayed frame %llu of its add"), (unsigned long long)AddFrame), StateCache->ReadCapturedState(Added, StateCache->FreshFrameAtOrBefore(AddFrame), Captured)))
			{
				TestTrue(FString::Printf(TEXT("that slot holds an identity local; got X %s"), *Captured.Summary.X.ToString()),
					Captured.Summary.X.IsNearlyZero() && Captured.Summary.R.Equals(FQuat::Identity) && Captured.Summary.S.Equals(FVector::OneVector));
			}
			if (TestTrue(FString::Printf(TEXT("the added component holds a slot at the capture after the replayed frame %llu of its add"), (unsigned long long)AddFrame), StateCache->ReadCapturedState(Added, AddFrame + 1, Captured)))
			{
				TestTrue(FString::Printf(TEXT("that slot holds what the replay wrote, X %.0f; got X %s"), NoTransformWriteX, *Captured.Summary.X.ToString()), FMath::IsNearlyEqual(Captured.Summary.X.X, NoTransformWriteX, 1.0));
			}
			const double ClientX = Added->GetLocalFTransformUntracked().GetLocation().X;
			TestTrue(FString::Printf(TEXT("the replay left the entity where its write puts it, at X %.0f: got %.1f"), NoTransformWriteX, ClientX), FMath::IsNearlyEqual(ClientX, NoTransformWriteX, 1.0));
		});

		// The handler moves the child forward each run instead of placing it, from a frame behind the head on.
		// The write that adds the component runs in the replay the late correction starts, at that frame,
		// and that replay goes on moving the entity up to the head while nothing tracks the component yet.
		// The captures it leaves must each hold the pose of their own frame all the same:
		// a rewind into them then replays from where the entity stood at that frame,
		// and from then on every forward run advances the entity by the motion of its own delta time, nothing more.
		It("replay adds no step after a predicted add", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformTarget))
			{
				return;
			}
			PrepareClientForPredictedAdd();
			const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("the client's state cache"), StateCache);
			const double MoveSecondsBack = 2.0 * CorrectionSecondsBack;
			const TOptional<uint64> MoveFromFrame = SlotSecondsBehindHead(*StateCache, Fixture.ClientContext.World, MoveSecondsBack);
			if (!TestTrue(FString::Printf(TEXT("the client holds a slot %.1f s behind its head"), MoveSecondsBack), MoveFromFrame.IsSet()))
			{
				return;
			}
			ClientProbe->NoTransformTargetMovedFromFrame = MoveFromFrame;
			ClientProbe->bNoTransformTargetExposed = true;
			// One late correction that deep: the replay it starts adds the component at that frame and moves the entity up to the head.
			CorrectPredictedVarsSecondsBehindHead(ClientProbe, MoveSecondsBack);
			const bool bResimMoved = TickUntilWithin([this]() { return ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ true) > 0; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("a replayed run of the client's handler moved the target within %.1f s of the late correction\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bResimMoved))
			{
				return;
			}
			const verse::transform_component* Added = ClientNoTransform->GetComponentByType<verse::transform_component>();
			ENTITY_TEST_NOT_NULL(TEXT("the replayed write gave the entity a transform component"), Added);
			// The frames that replay moved the entity in: the add's, and the last one before the head.
			uint64 AddFrame = TNumericLimits<uint64>::Max();
			uint64 LastResimulatedFrame = 0;
			for (const FPredictedTransformAccess& Access : ClientProbe->Accesses)
			{
				if (Access.Target == EPredictedTransformTarget::NoTransformWrite)
				{
					AddFrame = FMath::Min(AddFrame, Access.Frame);
					LastResimulatedFrame = FMath::Max(LastResimulatedFrame, Access.Frame);
				}
			}
			TestEqual(FString::Printf(TEXT("no forward run moved the target before that replay\n%s"), *ClientProbe->Dump()), ClientProbe->CountAccesses(EPredictedTransformTarget::NoTransformWrite, /*bResimulating*/ false), 0);
			if (!TestTrue(FString::Printf(TEXT("the replay that added the component went on moving the entity for several frames: it ran frames %llu to %llu\n%s"), (unsigned long long)AddFrame, (unsigned long long)LastResimulatedFrame, *ClientProbe->Dump()),
				LastResimulatedFrame > AddFrame + 2))
			{
				return;
			}
			const bool bTracked = TickUntilWithin([this, Added]() { return IsTrackedOnClient(Added); }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client tracks the component the replayed write added within %.1f s\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bTracked))
			{
				return;
			}

			// The captures from the add's to the one after the last frame that replay ran, each one's local X for the log:
			// how many hold no slot for the component, or do not stand forward of the capture before.
			FString Captures;
			auto CountCapturesNotForward = [StateCache, Added, AddFrame, LastResimulatedFrame, &Captures]() -> int32
			{
				Captures.Reset();
				int32 NotForward = 0;
				TOptional<double> PreviousX;
				for (uint64 Frame = AddFrame; Frame <= LastResimulatedFrame + 1; ++Frame)
				{
					if (StateCache->FreshFrameAtOrBefore(Frame) != Frame)
					{
						continue;
					}
					FCadenceSourceState Slot;
					const bool bHeld = StateCache->ReadCapturedState(Added, Frame, Slot);
					Captures += bHeld ? FString::Printf(TEXT(" %llu:%.1f"), (unsigned long long)Frame, Slot.Summary.X.X) : FString::Printf(TEXT(" %llu:-"), (unsigned long long)Frame);
					NotForward += (!bHeld || (PreviousX.IsSet() && Slot.Summary.X.X < PreviousX.GetValue() + WriteStepTolerance)) ? 1 : 0;
					if (bHeld)
					{
						PreviousX = Slot.Summary.X.X;
					}
				}
				return NotForward;
			};
			// A replay the driver deferred comes a few frames later: waited for no longer than one late correction's period.
			TickUntilWithin([&CountCapturesNotForward]() { return CountCapturesNotForward() == 0; }, CorrectionEverySeconds);
			const int32 CapturesNotForward = CountCapturesNotForward();
			TestEqual(FString::Printf(TEXT("every capture from the add at frame %llu to the one after frame %llu, the last that replay ran, holds the pose of its own frame, forward of the capture before: %d do not; captures:%s"),
				(unsigned long long)AddFrame, (unsigned long long)LastResimulatedFrame, CapturesNotForward, *Captures), CapturesNotForward, 0);
			// The forward runs up to here started from what the replay that added the component left.
			// Nothing tracked the component in that replay, so under the variable frame its alignment steps moved the entity past its frames,
			// and the replay asked at registration took that back between two forward runs.
			// Those runs are counted for the log, and the runs from here on are judged.
			const int32 FirstJudgedAccess = ClientProbe->Accesses.Num();

			// A rewind into those frames, halfway between the add and the last of them, then late corrections for a while.
			const int32 RewindsBefore = AddedTransformRewinds.Num();
			CorrectPredictedVarsAtFrame(ClientProbe, (AddFrame + LastResimulatedFrame) / 2);
			ObserveForSeconds(ObservationSeconds);
			int32 RewindsIntoResimulatedFrames = 0;
			for (int32 Index = RewindsBefore; Index < AddedTransformRewinds.Num(); ++Index)
			{
				RewindsIntoResimulatedFrames += (AddedTransformRewinds[Index].Frame > AddFrame && AddedTransformRewinds[Index].Frame <= LastResimulatedFrame) ? 1 : 0;
			}
			int32 Steps = 0;
			FString WrongSummary;
			const int32 Wrong = CountForwardStepsOff(EPredictedTransformTarget::NoTransformWrite, FirstJudgedAccess, WriteSpeedX, WriteStepTolerance, Steps, WrongSummary);
			int32 AllSteps = 0;
			FString AllWrongSummary;
			const int32 AllWrong = CountForwardStepsOff(EPredictedTransformTarget::NoTransformWrite, 0, WriteSpeedX, WriteStepTolerance, AllSteps, AllWrongSummary);
			AddInfo(FString::Printf(TEXT("the handler moves the target from frame %llu on; the replay that added the component ran frames %llu to %llu; %d of the %d rewinds since began in the frames after the add; %d forward runs judged, %d off%s; %d earlier, %d off%s; captures before those rewinds:%s"),
				(unsigned long long)MoveFromFrame.GetValue(), (unsigned long long)AddFrame, (unsigned long long)LastResimulatedFrame, RewindsIntoResimulatedFrames, AddedTransformRewinds.Num() - RewindsBefore, Steps, Wrong, *WrongSummary,
				AllSteps - Steps, AllWrong - Wrong, *AllWrongSummary, *Captures));
			TestTrue(FString::Printf(TEXT("a rewind began in the frames that replay ran after the add, %llu to %llu: %d did\n%s"), (unsigned long long)(AddFrame + 1), (unsigned long long)LastResimulatedFrame, RewindsIntoResimulatedFrames, *ClientProbe->Dump()),
				RewindsIntoResimulatedFrames >= 1);
			TestTrue(FString::Printf(TEXT("forward runs moved the target over %.1f s, got %d"), ObservationSeconds, Steps), Steps >= 1);
			TestEqual(FString::Printf(TEXT("every forward run after the replay asked at registration advanced the entity by the motion of its own delta time, nothing more: %d of %d did not%s\n%s"), Wrong, Steps, *WrongSummary, *ClientProbe->Dump(120)), Wrong, 0);
		});

		// The client alone adds the component and goes on writing it, the server never does,
		// and the server keeps sending for the read target all along.
		// The misprediction timeout takes the added transform for one the server never sent a state for, and corrects nothing.
		It("silence leaves a predicted add alone", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformTarget))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.StateCache.MispredictTimeout.Enable"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
			const verse::transform_component* Added = nullptr;
			uint64 AddFrame = 0;
			if (!AddTransformByClientPrediction(Added, AddFrame))
			{
				return;
			}
			CorrectionReportHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report)
			{
				if (Report.bTimeoutCorrected && ClientNoTransform != nullptr && Report.Object == ClientNoTransform->GetComponentByType<verse::transform_component>())
				{
					++AddedTransformTimeoutCorrections;
				}
			});
			// The read target moves on the server: its landings tell the client the server is past the frames the judge looks at.
			StartMoving(ServerRead, ClientRead);
			ObserveForSeconds(ObservationSeconds);
			UE::Cadence::Reports::OnCorrection().Remove(CorrectionReportHandle);
			CorrectionReportHandle.Reset();

			TestTrue(FString::Printf(TEXT("the client heard from the server meanwhile: the read target holds a landed state (tracked %s)"), IsTrackedOnClient(ClientRead) ? TEXT("yes") : TEXT("no")), HasLandedSlot(ClientRead));
			TestEqual(FString::Printf(TEXT("no misprediction timeout corrected the added component in %.1f s of the server's silence about it"), ObservationSeconds), AddedTransformTimeoutCorrections, 0);
			const double ClientX = Added->GetLocalFTransformUntracked().GetLocation().X;
			TestTrue(FString::Printf(TEXT("the entity sits where the prediction writes it, at X %.0f: got %.1f"), NoTransformWriteX, ClientX), FMath::IsNearlyEqual(ClientX, NoTransformWriteX, 1.0));
		});

		// A child without a transform component under an origin-based parent,
		// written on the client where the add policy lets the write add one:
		// the component the write adds composes over that parent, so it is origin-based from its first write,
		// and the origin-write policy judges it by its parent before the component exists.
		// Reads are let through here, so only the write gate can refuse.
		// The client goes first, with no component anywhere yet, so the write it refuses is the one that would add it.
		// Only the client's first run after the exposure gets the child, so the spec judges that one refusal.
		// The server, where nothing is refused, then adds the component and replicates it.
		It("origin write refused where it adds the component", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformUnderOrigin | EProbeWorlds::IdentityOrigin))
			{
				return;
			}
			// The policies before the origin: the handler's descendant read runs under it from the moment it lands.
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformAdd"), 0);
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
			AddExpectedError(TEXT("can't write the transform"), EAutomationExpectedErrorFlags::Contains, 0);
			if (!GiveDescendantParentTheIdentityOrigin())
			{
				return;
			}
			// The client first, no component anywhere yet: the write it refuses is the one that would add the component.
			const int32 ClientRunsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true);
			ClientProbe->OnRunBegin = [this, Runs = 0](uint64, bool) mutable
			{
				if (++Runs > 1) //-V547
				{
					ClientProbe->OriginWriteEntity.Reset();
				}
			};
			ClientProbe->OriginWriteEntity = ClientNoTransform;
			const bool bClientRan = TickUntilWithin([this, ClientRunsBefore]() { return ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true) > ClientRunsBefore; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client's handler ran within %.1f s of exposing the child to it\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bClientRan))
			{
				return;
			}
			TickForSeconds(ObservationSeconds);
			const int32 ClientRuns = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true) - ClientRunsBefore;
			TestTrue(FString::Printf(TEXT("the client kept running its handler after the child was exposed: %d runs\n%s"), ClientRuns, *ClientProbe->Dump()), ClientRuns > 1);
			TestNull(TEXT("the client's prediction added no transform component to the child under the origin-based parent"), ClientNoTransform->GetComponentByType<verse::transform_component>());
			const int32 ClientWrites = ClientProbe->CountAccesses(EPredictedTransformTarget::OriginWrite, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::OriginWrite, /*bResimulating*/ true);
			TestEqual(FString::Printf(TEXT("the client recorded no write to the child under the origin-based parent, its run unwound by the runtime error: %d recorded\n%s"), ClientWrites, *ClientProbe->Dump()), ClientWrites, 0);

			// The server, where nothing is refused, adds the component and replicates it to the client.
			ServerProbe->OriginWriteEntity = ServerNoTransform;
			const bool bServerWrote = TickUntilWithin([this]() { return ServerNoTransform->GetComponentByType<verse::transform_component>() != nullptr; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the server's write gave the child a transform component within %.1f s of exposing it\n%s"), RegistrationSeconds, *ServerProbe->Dump()), bServerWrote))
			{
				return;
			}
			verse::transform_component* ServerTransform = ServerNoTransform->GetComponentByType<verse::transform_component>();
			const FVector ServerLocation = ServerTransform->GetGlobalFTransform().GetLocation();
			TestTrue(FString::Printf(TEXT("the server's write landed at the asked global X %.0f; got %s"), OriginWriteX, *ServerLocation.ToString()), ServerLocation.Equals(FVector(OriginWriteX, 0.0, 0.0), 1.0));
			const bool bReplicated = TickUntilWithin([this, ServerTransform]() { return Fixture.TestWorld->FindReplicatedObjectOnClient(ServerTransform, Fixture.ClientId) != nullptr; }, RegistrationSeconds);
			verse::transform_component* ReplicatedTransform = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerTransform, Fixture.ClientId);
			verse::transform_component* ClientTransform = ClientNoTransform->GetComponentByType<verse::transform_component>();
			TestTrue(FString::Printf(TEXT("the server's transform component replicated to the client within %.1f s"), RegistrationSeconds), bReplicated);
			TestTrue(TEXT("the client child's transform component is the replicated one, not one its prediction added under the origin-based parent"), ClientTransform != nullptr && ClientTransform == ReplicatedTransform);
		});

		// The same write with every policy letting it through and reads under an origin answering the identity:
		// the local of the component the write adds is derived against the parent's global by the graph's own read,
		// no <predicts> read of the parent, so the child sits where the write asked.
		// The client alone writes, so no server component replicates in to stand in for the prediction's own.
		It("global write composes over an origin-based parent", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::NoTransformUnderOrigin | EProbeWorlds::IdentityOrigin))
			{
				return;
			}
			// The policies before the origin: the handler's descendant read runs under it from the moment it lands.
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformAdd"), 0);
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformWrite"), 0);
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 2);
			AddExpectedMessagePlain(TEXT("can't read the transform"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			if (!GiveDescendantParentTheIdentityOrigin())
			{
				return;
			}
			ClientProbe->OriginWriteEntity = ClientNoTransform;
			const bool bClientWrote = TickUntilWithin([this]() { return ClientProbe->CountAccesses(EPredictedTransformTarget::OriginWrite, /*bResimulating*/ false) > 0; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client's handler wrote the child within %.1f s of exposing it\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bClientWrote))
			{
				return;
			}
			const verse::transform_component* ClientTransform = ClientNoTransform->GetComponentByType<verse::transform_component>();
			ENTITY_TEST_NOT_NULL(TEXT("the client's write gave the child a transform component"), ClientTransform);
			const FVector Asked(OriginWriteX, 0.0, 0.0);
			const FVector ClientLocation = ClientTransform->GetGlobalFTransform().GetLocation();
			TestTrue(FString::Printf(TEXT("the client's write put the child at the asked global %s, its local derived against the origin-based parent at Y %.0f; got %s"), *Asked.ToString(), DescendantParentY, *ClientLocation.ToString()), ClientLocation.Equals(Asked, 1.0));
		});

		// The handler reads the descendant's global and never touches its parent, whose motion the global depends on.
		It("descendant read registers the ancestors", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			const bool bTracked = TickUntilWithin([this]() { return IsTrackedOnClient(ClientDescendant) && IsTrackedOnClient(ClientDescendantParent); }, RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("the client tracks the descendant and its parent within %.1f s of the first predicted global read (descendant %s, parent %s)\n%s"), RegistrationSeconds,
				IsTrackedOnClient(ClientDescendant) ? TEXT("tracked") : TEXT("untracked"), IsTrackedOnClient(ClientDescendantParent) ? TEXT("tracked") : TEXT("untracked"), *ClientProbe->Dump()), bTracked);
		});

		It("replayed read starts behind the head", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			CheckResimulatedReadsStartBehindHead(EPredictedTransformTarget::Read, ServerRead, ClientRead);
		});

		// The parent moves.
		// The handler reads the descendant's global, which follows it, and never touches the parent.
		It("replayed descendant read behind head", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			CheckResimulatedReadsStartBehindHead(EPredictedTransformTarget::DescendantRead, ServerDescendantParent, ClientDescendantParent);
		});

		// A target predicted code first touches inside a replay: the replayed read registers it
		// as a forward one would, at the next tracked-object sync.
		It("first replayed read registers the entity", [this]()
		{
			int32 GateOpened = 0;
			if (!SetUpWorlds(EProbeWorlds::None) || !OpenLateReadTargetInAResim(GateOpened))
			{
				return;
			}
			const bool bTracked = ObserveUntilWithin([this]() { return IsTrackedOnClient(ClientLateRead); }, RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("the client tracks the late target within %.1f s of its first replayed read\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bTracked);
		});

		// Once tracked, the late target's ring fills behind the newest landing like any other's
		// and replays read its landed history.
		// The replays before that, which the info line lists first, find no history for it.
		It("entity tracked in replay replays history", [this]()
		{
			int32 GateOpened = 0;
			if (!SetUpWorlds(EProbeWorlds::None) || !OpenLateReadTargetInAResim(GateOpened))
			{
				return;
			}
			ObserveForSeconds(ObservationSeconds);
			CheckReadPasses(EPredictedTransformTarget::LateRead, GateOpened);
		});

		// The handler reads the origin read target's global,
		// which follows the origin entity, a sibling the handler never touches.
		// Under policy 0 a client may read a transform that follows an origin,
		// the one policy where the origin link still rewinds.
		// The spec exposes the target once the worlds are up.
		It("read registers the origin", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
			ExposeOriginRead();
			const bool bTracked = TickUntilWithin([this]() { return IsTrackedOnClient(ClientOriginRead) && IsTrackedOnClient(ClientOrigin); }, RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("the client tracks the origin read target and its origin within %.1f s of the first predicted global read (target %s, origin %s)\n%s"), RegistrationSeconds,
				IsTrackedOnClient(ClientOriginRead) ? TEXT("tracked") : TEXT("untracked"), IsTrackedOnClient(ClientOrigin) ? TEXT("tracked") : TEXT("untracked"), *ClientProbe->Dump()), bTracked);
		});

		// The origin entity moves.
		// The handler reads the origin read target's global, which follows it,
		// under policy 0 and once the spec exposes the target.
		It("replayed read follows a moving origin", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
			ExposeOriginRead();
			CheckResimulatedReadsStartBehindHead(EPredictedTransformTarget::OriginRead, ServerOrigin, ClientOrigin);
		});

		// The origin read target follows the write target, which the client's own handler moves in every run.
		// The server moves the write target on its own as well, so the replays that carry that move write it elsewhere than the forward runs did.
		// The handler reads the origin read target after it wrote the write target, in a replayed run as in a forward one:
		// the read must be that write, the target over its origin as the replay moves it and not over what a capture recorded of it.
		It("replayed read follows an origin the prediction moves", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::WriteTargets))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
			// Giving an origin keeps the global and re-derives the local, and the probe finds the target by its local Y, so the local is set again.
			GiveOriginOnServer(ServerOriginRead, ServerWrite, EOriginGivenAs::Entity);
			ServerOriginRead->GetComponentByType<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(0.0, OriginReadY, 0.0)));
			const bool bFollows = TickUntilWithin([this]() { return FollowsOnClient(ClientOriginRead, ClientWrite->GetEntity(), EOriginGivenAs::Entity); }, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client's origin read target follows the write target within %.0f s"), MaxSetupSeconds), bFollows))
			{
				return;
			}
			ExposeOriginRead();
			// The read's registration and a ring filled behind it, ahead of the server's own move.
			TickForSeconds(RegistrationSeconds);
			// Nothing predicted on the client knows of this move, so a replay has to carry it.
			verse::transform_component* ServerWriteTransform = ServerWrite->GetComponentByType<verse::transform_component>();
			FTransform Nudged = ServerWriteTransform->GetLocalFTransform();
			Nudged.AddToTranslation(FVector(ServerNudgeX, 0.0, 0.0));
			ServerWriteTransform->SetLocalFTransform(Nudged);
			const int32 From = ClientProbe->Accesses.Num();
			TickForSeconds(ObservationSeconds);

			// The target sits at its origin's own X, so a read and the write before it agree to the unit's fraction.
			const double Tolerance = 0.01;
			const double CarriedMoveX = 0.5 * ServerNudgeX;
			const TMap<uint64, double> ForwardWriteX = ForwardXByFrame(EPredictedTransformTarget::Write);
			TOptional<FPredictedTransformAccess> RunWrite;
			int32 Runs = 0;
			int32 ResimulatedRuns = 0;
			int32 ResimulatedRunsCarryingMove = 0;
			int32 Off = 0;
			FString Summary;
			for (int32 Index = From; Index < ClientProbe->Accesses.Num(); ++Index)
			{
				const FPredictedTransformAccess& Access = ClientProbe->Accesses[Index];
				// Every run opens with its read of the read target, writes the write target next and reads the origin read target after it.
				if (Access.Target == EPredictedTransformTarget::Read)
				{
					RunWrite.Reset();
				}
				else if (Access.Target == EPredictedTransformTarget::Write)
				{
					RunWrite = Access;
				}
				else if (Access.Target == EPredictedTransformTarget::OriginRead && RunWrite.IsSet())
				{
					++Runs;
					if (Access.bResimulating)
					{
						++ResimulatedRuns;
						const double* ForwardWrite = ForwardWriteX.Find(Access.Frame);
						ResimulatedRunsCarryingMove += (ForwardWrite != nullptr && RunWrite->X - *ForwardWrite >= CarriedMoveX) ? 1 : 0;
					}
					if (!FMath::IsNearlyEqual(Access.X, RunWrite->X, Tolerance))
					{
						++Off;
						if (Off <= 6)
						{
							Summary += FString::Printf(TEXT(" [frame %llu, %s: read %.2f, wrote %.2f]"), (unsigned long long)Access.Frame, Access.bResimulating ? TEXT("replayed") : TEXT("forward"), Access.X, RunWrite->X);
						}
					}
				}
			}
			AddInfo(FString::Printf(TEXT("%d runs wrote the origin and read the target in %.1f s after the server's %.0f-unit move of the origin: %d of them replayed, %d of those writing the origin %.0f units or more ahead of the forward write of their frame; %d reads off the write of their run%s"),
				Runs, ObservationSeconds, ServerNudgeX, ResimulatedRuns, ResimulatedRunsCarryingMove, CarriedMoveX, Off, *Summary));
			TestTrue(FString::Printf(TEXT("at least one replayed run wrote the origin and read the target within %.1f s\n%s"), ObservationSeconds, *ClientProbe->Dump()), ResimulatedRuns >= 1);
			TestTrue(FString::Printf(TEXT("at least one replayed run carried the server's move, writing the origin %.0f units or more ahead of the forward write of its frame: %d of %d did\n%s"),
				CarriedMoveX, ResimulatedRunsCarryingMove, ResimulatedRuns, *ClientProbe->Dump()), ResimulatedRunsCarryingMove >= 1);
			TestEqual(FString::Printf(TEXT("in every run the read of the origin read target is the write the run just made to its origin (within %.2f units): %d of %d are off%s\n%s"),
				Tolerance, Off, Runs, *Summary, *ClientProbe->Dump()), Off, 0);
		});

		// The server closes the chain on itself: the origin entity's global follows the origin read target,
		// whose global follows the origin entity.
		// Nothing refuses that at runtime and the engine survives it in its transform reevaluation.
		// The client's predicted read must end its walk up the chain as well,
		// with the handler still running and both entities tracked, under policy 0 and once the spec exposes the target.
		It("origin loop ends the walk", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
			ExposeOriginRead();
			CallOn(Fixture.ServerContext.World, [this]()
			{
				ServerProbe->SetOriginEntity(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerOrigin), TNonNullPtr<verse::entity>(ServerOriginRead));
			});
			const bool bLooped = TickUntilWithin([this]() { return verse::transform_component::GetOriginParentEntity(ClientOrigin->GetEntity()) == ClientOriginRead->GetEntity(); }, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("the origin loop landed on the client within %.0f s"), MaxSetupSeconds), bLooped))
			{
				return;
			}
			const int32 ReadsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::OriginRead, /*bResimulating*/ false);
			TickForSeconds(RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("the client kept reading the origin read target under the loop over %.1f s\n%s"), RegistrationSeconds, *ClientProbe->Dump()),
				ClientProbe->CountAccesses(EPredictedTransformTarget::OriginRead, /*bResimulating*/ false) > ReadsBefore);
			TestTrue(FString::Printf(TEXT("the client tracks the origin read target and its origin under the loop (target %s, origin %s)"),
				IsTrackedOnClient(ClientOriginRead) ? TEXT("tracked") : TEXT("untracked"), IsTrackedOnClient(ClientOrigin) ? TEXT("tracked") : TEXT("untracked")),
				IsTrackedOnClient(ClientOriginRead) && IsTrackedOnClient(ClientOrigin));
		});

		// A switch from one origin entity to another, each given as the entity itself: RewindAcrossOriginSwitch holds what the replays must read.
		It("rewind across an origin switch", [this]()
		{
			RewindAcrossOriginSwitch(EOriginGivenAs::Entity);
		});

		// The same switch with both origins given as entity_origin objects.
		// Such an object is its own origin proxy, not the proxy of an entity:
		// a frame captured under one must be recorded and replayed as a frame captured under an entity's proxy is.
		It("rewind across a switch between entity_origin objects", [this]()
		{
			RewindAcrossOriginSwitch(EOriginGivenAs::EntityOriginObject);
		});

		// The origin entity moves and the handler reads the origin read target, which follows it.
		// The server then removes the origin entity, and the client's copy goes with it: the target stays where the origin left it.
		// The late corrections rewind the client behind the removal, where nothing is left to follow.
		// Each replayed frame must find the target where its forward run found it, from what the captures recorded of the origin,
		// not where the origin stood last.
		It("removed origin replays where it stood", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
			ExposeOriginRead();
			StartMoving(ServerOrigin, ClientOrigin);
			ObserveForSeconds(RegistrationSeconds);
			// The mover is about to go, so the test stops placing it.
			Mover = FServerMover();
			CorrectionSecondsBackOverride = OriginChangeCorrectionSecondsBack;
			const TWeakObjectPtr<verse::entity> ClientOriginEntity(ClientOrigin->GetEntity());
			ClientOrigin = nullptr;
			ServerProbeEntity->RemoveEntitiesNative({ TNotNull<verse::entity*>(ServerOrigin) });
			ServerOrigin = nullptr;
			// The test stands on the client's copy being garbage once removed: a copy replication left valid would still be followed.
			const bool bGarbage = ObserveUntilWithin([&ClientOriginEntity]() { return !ClientOriginEntity.IsValid(); }, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client's copy of the origin is garbage within %.0f s of the removal"), MaxSetupSeconds), bGarbage))
			{
				return;
			}
			const uint64 GoneFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
			// Every replayed frame gets a proxy of the replay's own, the newest ones too: the present alone puts back the one replication left.
			const UObject* ReplicatedProxy = UE::FTransformResimulationUtils::GetOriginProxy(*ClientOriginRead);
			const int32 From = ClientProbe->Accesses.Num();
			ObserveForSeconds(ObservationSeconds);
			CheckResimulatedReadsMatchForward(EPredictedTransformTarget::OriginRead, From, GoneFrame);
			TestTrue(TEXT("the replays over, the origin proxy replication left on the client's target is back in place"),
				ReplicatedProxy != nullptr && UE::FTransformResimulationUtils::GetOriginProxy(*ClientOriginRead) == ReplicatedProxy);
		});

		// The read target follows an origin the client does not have: the server keeps it past the cull distance,
		// so the origin proxy reaches the client with no entity, and the target reads the fallback transform the server publishes with the proxy.
		// The server moves that origin, the fallback follows it, and the late corrections rewind the client.
		// Each replayed frame must find the target where its forward run found it, from what its capture recorded of the fallback:
		// the fallback in place tells where the origin stands now.
		// One proxy of the state source's own serves every resimulation, under no entity.
		// The replays over, the proxy replication left is back in place.
		It("origin the client does not have replays as read", [this]()
		{
			verse::entity* ServerFarOrigin = nullptr;
			const UObject* ReplicatedProxy = nullptr;
			if (!SetUpWorlds(EProbeWorlds::None) || !GiveReadTargetAnOriginOutOfRange(ServerFarOrigin, ReplicatedProxy))
			{
				return;
			}
			WatchReadTargetOriginProxyInResims(ReplicatedProxy);
			const uint64 ObservedFromFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
			const int32 From = ClientProbe->Accesses.Num();
			ObserveForSeconds(ObservationSeconds);
			CheckResimulatedReadsMatchForward(EPredictedTransformTarget::Read, From, ObservedFromFrame);
			AddInfo(FString::Printf(TEXT("%d resimulations observed in %.1f s: %d proxies of the replay's own in place across them, %d of them inside the target's entity"),
				ObservedResimulations, ObservationSeconds, ResimulatedOriginProxies.Num(), ResimulatedOriginProxiesInTargetEntity));
			TestTrue(FString::Printf(TEXT("at least three resimulations replayed the target within %.1f s: %d did"), ObservationSeconds, ObservedResimulations), ObservedResimulations >= 3);
			TestEqual(FString::Printf(TEXT("one proxy of the replay's own serves every resimulation: %d served %d resimulations"), ResimulatedOriginProxies.Num(), ObservedResimulations), ResimulatedOriginProxies.Num(), 1);
			TestEqual(TEXT("no proxy of the replay's own sits inside the target's entity, where keeping it would hold the entity"), ResimulatedOriginProxiesInTargetEntity, 0);

			// A fallback that never reached the client would leave every read where it was, forward and replayed alike.
			TOptional<double> FirstForwardX;
			double LastForwardX = 0.0;
			for (int32 Index = From; Index < ClientProbe->Accesses.Num(); ++Index)
			{
				const FPredictedTransformAccess& Access = ClientProbe->Accesses[Index];
				if (Access.Target == EPredictedTransformTarget::Read && !Access.bResimulating)
				{
					FirstForwardX = FirstForwardX.Get(Access.X);
					LastForwardX = Access.X;
				}
			}
			const double ForwardTravel = FirstForwardX.IsSet() ? LastForwardX - FirstForwardX.GetValue() : 0.0;
			TestTrue(FString::Printf(TEXT("the client's forward reads followed the fallback the server publishes, the origin moving %.0f units a second: they travelled %.1f units in %.1f s"), ServerSpeedX, ForwardTravel, ObservationSeconds),
				ForwardTravel >= 0.5 * ServerSpeedX * ObservationSeconds);
			TestFalse(TEXT("the client still has no copy of the origin"), Fixture.TestWorld->DoesReplicatedObjectExistOnClient(ServerFarOrigin, Fixture.ClientId));
			TestTrue(TEXT("the replays over, the origin proxy replication left on the client's target is back in place"),
				ReplicatedProxy != nullptr && UE::FTransformResimulationUtils::GetOriginProxy(*ClientRead) == ReplicatedProxy);
		});

		// The same target under the same origin, its read tracked, and then the read policy refuses the read.
		// The policy is the switch for the whole of it: from there nothing of the origin is recorded or put back,
		// so every replayed frame composes over the proxy replication left, as the present does.
		It("refused origin read replays under the origin in place", [this]()
		{
			verse::entity* ServerFarOrigin = nullptr;
			const UObject* ReplicatedProxy = nullptr;
			if (!SetUpWorlds(EProbeWorlds::None) || !GiveReadTargetAnOriginOutOfRange(ServerFarOrigin, ReplicatedProxy))
			{
				return;
			}
			// Policy 2 reads as the identity transform with a warning: the handler keeps running, and the late corrections keep rewinding the client.
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 2);
			AddExpectedMessagePlain(TEXT("can't read the transform"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			WatchReadTargetOriginProxyInResims(ReplicatedProxy);
			ObserveForSeconds(ObservationSeconds);
			AddInfo(FString::Printf(TEXT("%d resimulations observed in %.1f s under the refusing policy: %d proxies of the replay's own in place across them, %d replayed runs without the replicated proxy in place"),
				ObservedResimulations, ObservationSeconds, ResimulatedOriginProxies.Num(), ResimulatedRunsWithoutReplicatedProxy));
			TestTrue(FString::Printf(TEXT("at least three resimulations replayed the target within %.1f s of the refusal: %d did"), ObservationSeconds, ObservedResimulations), ObservedResimulations >= 3);
			TestEqual(TEXT("no proxy of the replay's own stands in for the origin once the read is refused"), ResimulatedOriginProxies.Num(), 0);
			TestEqual(TEXT("every replayed run finds the origin proxy replication left in place"), ResimulatedRunsWithoutReplicatedProxy, 0);
			TestTrue(TEXT("the origin proxy replication left on the client's target is in place"),
				ReplicatedProxy != nullptr && UE::FTransformResimulationUtils::GetOriginProxy(*ClientRead) == ReplicatedProxy);
		});

		// The read target stands still under its parent, and the other origin stands still far along X, at the parent's own Y.
		// The server gives the target that origin, keeping the target's global.
		// The late corrections rewind the client behind the frame that landed in, where the target followed its parent.
		// Each replayed frame must find the target where its forward run found it:
		// a frame read with its local over the origin lands thousands of units away.
		// The replays over, the target follows the origin again.
		It("rewind across an origin set", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None) || !CreateOtherOrigin(0.0))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
			ObserveForSeconds(RegistrationSeconds);
			CorrectionSecondsBackOverride = OriginChangeCorrectionSecondsBack;
			const TOptional<uint64> LandedBefore = NewestLandedFrameOf(ClientRead);
			double SetX = 0.0;
			if (!SwitchOriginToOther(ServerRead, ClientRead, EOriginGivenAs::Entity, SetX))
			{
				return;
			}
			const bool bLanded = ObserveUntilWithin([this, &LandedBefore]() { return NewestLandedFrameOf(ClientRead) != LandedBefore; }, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("the server's state of the set landed on the client's target within %.0f s"), MaxSetupSeconds), bLanded))
			{
				return;
			}
			const uint64 SetFrame = NewestLandedFrameOf(ClientRead).GetValue();
			const int32 From = ClientProbe->Accesses.Num();
			ObserveForSeconds(ObservationSeconds);
			CheckResimulatedReadsMatchForward(EPredictedTransformTarget::Read, From, SetFrame);
			TestTrue(TEXT("the replays over, the client's target follows the other origin"),
				verse::transform_component::GetOriginParentEntity(ClientRead->GetEntity()) == ClientOtherOrigin->GetEntity());
		});

		// The read target stands still under the other origin, which stands still far along X, at the parent's own Y.
		// The server resets the target's origin, keeping the target's global: the target follows its parent again.
		// The late corrections rewind the client behind the frame that landed in, where the target followed the origin.
		// Each replayed frame must find the target where its forward run found it, though no origin is left in place:
		// a frame read with its local over the parent lands thousands of units away.
		// The replays over, the target follows its parent again.
		It("rewind across an origin reset", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None) || !CreateOtherOrigin(0.0))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
			double SetX = 0.0;
			if (!SwitchOriginToOther(ServerRead, ClientRead, EOriginGivenAs::Entity, SetX))
			{
				return;
			}
			// Long enough under the origin that the replays behind the reset start in frames that followed it.
			ObserveForSeconds(RegistrationSeconds + OriginChangeCorrectionSecondsBack);
			CorrectionSecondsBackOverride = OriginChangeCorrectionSecondsBack;
			const TOptional<uint64> LandedBefore = NewestLandedFrameOf(ClientRead);
			CallOn(Fixture.ServerContext.World, [this]()
			{
				ServerRead->GetComponentByType<verse::transform_component>()->ResetOrigin();
			});
			const verse::entity* ClientParent = ClientRead->GetEntity()->GetParentNative();
			const bool bReset = ObserveUntilWithin([this, ClientParent, &LandedBefore]()
			{
				return verse::transform_component::GetOriginParentEntity(ClientRead->GetEntity()) == ClientParent && NewestLandedFrameOf(ClientRead) != LandedBefore;
			}, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client's target follows its parent, the server's state of the reset landed, within %.0f s\n%s"), MaxSetupSeconds, *ClientProbe->Dump()), bReset))
			{
				return;
			}
			const uint64 ResetFrame = NewestLandedFrameOf(ClientRead).GetValue();
			const int32 From = ClientProbe->Accesses.Num();
			ObserveForSeconds(ObservationSeconds);
			CheckResimulatedReadsMatchForward(EPredictedTransformTarget::Read, From, ResetFrame);
			TestTrue(TEXT("the replays over, the client's target follows its parent"),
				verse::transform_component::GetOriginParentEntity(ClientRead->GetEntity()) == ClientParent);
		});

		// The server gives the read target an origin that stands at the target's parent's own place:
		// the target's local transform stays as it was, so no transform of it lands with the change.
		// In the same frame the server jumps that origin away, and the target goes with it.
		// The client hears of both a few frames later, and the late corrections rewind it behind that.
		// A frame from the server's change on must be read under the origin, the jump ahead of its forward read,
		// which still found the target under its parent, and no frame from before the change may be.
		// The origin is tracked beforehand, through the descendant parent that follows it: the frame its jump landed in is the server's.
		It("origin given in place is filed at the server's frame", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::IdentityOrigin))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
			if (!GiveDescendantParentTheIdentityOrigin())
			{
				return;
			}
			const verse::transform_component* ClientIdentityOriginTransform = ClientIdentityOrigin->GetComponentByType<verse::transform_component>();
			if (!TestNotNull(TEXT("the transform component of the client's identity origin"), ClientIdentityOriginTransform))
			{
				return;
			}
			const bool bTracked = ObserveUntilWithin([this, ClientIdentityOriginTransform]() { return IsTrackedOnClient(ClientIdentityOriginTransform); }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client tracks the identity origin within %.1f s of the descendant parent following it\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bTracked))
			{
				return;
			}
			ObserveForSeconds(RegistrationSeconds);
			CorrectionSecondsBackOverride = OriginChangeCorrectionSecondsBack;
			const TOptional<uint64> LandedBefore = NewestLandedFrameOf(ClientIdentityOriginTransform);
			CallOn(Fixture.ServerContext.World, [this]()
			{
				ServerProbe->SetOriginEntity(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerRead), TNonNullPtr<verse::entity>(ServerIdentityOrigin));
			});
			ServerIdentityOrigin->GetComponentByType<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(OriginJumpX, 0.0, 0.0)));
			const bool bHeard = ObserveUntilWithin([this, ClientIdentityOriginTransform, &LandedBefore]()
			{
				return verse::transform_component::GetOriginParentEntity(ClientRead->GetEntity()) == ClientIdentityOrigin && NewestLandedFrameOf(ClientIdentityOriginTransform) != LandedBefore;
			}, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client's target follows the identity origin, whose jump landed, within %.0f s\n%s"), MaxSetupSeconds, *ClientProbe->Dump()), bHeard))
			{
				return;
			}
			const uint64 ChangeFrame = NewestLandedFrameOf(ClientIdentityOriginTransform).GetValue();
			// The forward run of this frame may have read the target under the origin already: the ones before it did not.
			const uint64 HeardFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
			const int32 From = ClientProbe->Accesses.Num();
			ObserveForSeconds(ObservationSeconds);

			const double Tolerance = ServerSpeedX * ToleranceSeconds;
			const TMap<uint64, double> ForwardX = ForwardXByFrame(EPredictedTransformTarget::Read);
			int32 FromChange = 0;
			int32 JumpAhead = 0;
			int32 BeforeChange = 0;
			int32 OffBeforeChange = 0;
			for (int32 Index = From; Index < ClientProbe->Accesses.Num(); ++Index)
			{
				const FPredictedTransformAccess& Access = ClientProbe->Accesses[Index];
				const double* Forward = (Access.Target == EPredictedTransformTarget::Read && Access.bResimulating) ? ForwardX.Find(Access.Frame) : nullptr;
				if (Forward == nullptr)
				{
					continue;
				}
				if (Access.Frame < ChangeFrame)
				{
					++BeforeChange;
					OffBeforeChange += FMath::IsNearlyEqual(Access.X, *Forward, Tolerance) ? 0 : 1;
				}
				else if (Access.Frame + 1 < HeardFrame)
				{
					++FromChange;
					JumpAhead += Access.X >= *Forward + OriginJumpX - Tolerance ? 1 : 0;
				}
			}
			AddInfo(FString::Printf(TEXT("%d replayed reads in %.1f s of frames from the server's change at frame %llu to the client hearing of it at frame %llu, %d of them a jump of %.0f ahead of their forward read; %d of frames before the change, %d of them off their forward read"),
				FromChange, ObservationSeconds, (unsigned long long)ChangeFrame, (unsigned long long)HeardFrame, JumpAhead, OriginJumpX, BeforeChange, OffBeforeChange));
			TestTrue(FString::Printf(TEXT("at least one replay reached a frame between the server's change at frame %llu and the client hearing of it at frame %llu, within %.1f s\n%s"),
				(unsigned long long)ChangeFrame, (unsigned long long)HeardFrame, ObservationSeconds, *ClientProbe->Dump()), FromChange >= 1);
			TestEqual(FString::Printf(TEXT("every replayed read of those frames is the origin's jump of %.0f units ahead of its forward read (within %.0f units), the target under the origin from the server's frame: %d of %d are\n%s"),
				OriginJumpX, Tolerance, JumpAhead, FromChange, *ClientProbe->Dump()), JumpAhead, FromChange);
			TestTrue(FString::Printf(TEXT("at least one replay reached behind the server's change at frame %llu\n%s"), (unsigned long long)ChangeFrame, *ClientProbe->Dump()), BeforeChange >= 1);
			TestEqual(FString::Printf(TEXT("no replayed read of a frame from before the server's change is off its forward read (within %.0f units): %d of %d are\n%s"),
				Tolerance, OffBeforeChange, BeforeChange, *ClientProbe->Dump()), OffBeforeChange, 0);
		});

		// An origin that is not an entity keeps a read policy of its own,
		// which judges every transform that follows one: itself, through an ancestor or through an entity origin.
		// The origin entity is given an actor as its origin, on the client copy alone and at a place that moves nothing.
		// The origin read target follows that entity, so its read is refused under the actor policy while the entity policy lets it through.
		// The descendant parent then gets the same, and its descendant's read is refused too.
		// With the two policies swapped both are read again: the entity policy no longer judges them.
		It("actor origin keeps its policy", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 0);
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.ActorOriginTransformRead"), 3);
			AddExpectedMessagePlain(TEXT("can't read the transform"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			ExposeOriginRead();
			const bool bReadUnderEntityOrigin = TickUntilWithin([this]() { return CountClientAccesses(EPredictedTransformTarget::OriginRead) > 0; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client read the origin read target under its entity origin within %.1f s of exposing it\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bReadUnderEntityOrigin))
			{
				return;
			}

			// Through an entity origin: the entity the target follows now follows an actor.
			GiveActorOriginOnClient(ClientOrigin);
			int32 OriginReadsBefore = CountClientAccesses(EPredictedTransformTarget::OriginRead);
			int32 DescendantReadsBefore = CountClientAccesses(EPredictedTransformTarget::DescendantRead);
			TickForSeconds(ObservationSeconds);
			TestEqual(FString::Printf(TEXT("the client recorded no read of the origin read target once its origin entity follows an actor, each run aborted at the read: %d recorded\n%s"),
				CountClientAccesses(EPredictedTransformTarget::OriginRead) - OriginReadsBefore, *ClientProbe->Dump()), CountClientAccesses(EPredictedTransformTarget::OriginRead) - OriginReadsBefore, 0);
			TestTrue(FString::Printf(TEXT("the client kept reading the descendant, which the handler reads ahead of the refused read, over %.1f s: %d reads"),
				ObservationSeconds, CountClientAccesses(EPredictedTransformTarget::DescendantRead) - DescendantReadsBefore), CountClientAccesses(EPredictedTransformTarget::DescendantRead) > DescendantReadsBefore);

			// Through an ancestor: the descendant's parent follows an actor too.
			GiveActorOriginOnClient(ClientDescendantParent);
			DescendantReadsBefore = CountClientAccesses(EPredictedTransformTarget::DescendantRead);
			const int32 ReadsBefore = CountClientAccesses(EPredictedTransformTarget::Read);
			TickForSeconds(ObservationSeconds);
			TestEqual(FString::Printf(TEXT("the client recorded no read of the descendant once its parent follows an actor, each run aborted at the read: %d recorded\n%s"),
				CountClientAccesses(EPredictedTransformTarget::DescendantRead) - DescendantReadsBefore, *ClientProbe->Dump()), CountClientAccesses(EPredictedTransformTarget::DescendantRead) - DescendantReadsBefore, 0);
			TestTrue(FString::Printf(TEXT("the client kept running its handler over %.1f s, no circuit breaker tripped: %d reads of the read target"),
				ObservationSeconds, CountClientAccesses(EPredictedTransformTarget::Read) - ReadsBefore), CountClientAccesses(EPredictedTransformTarget::Read) > ReadsBefore);

			// The entity policy refuses now and the actor policy lets through: neither target is the entity policy's to judge.
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 3);
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.ActorOriginTransformRead"), 0);
			OriginReadsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::OriginRead, /*bResimulating*/ false);
			DescendantReadsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::DescendantRead, /*bResimulating*/ false);
			const bool bReadAgain = TickUntilWithin([this, OriginReadsBefore, DescendantReadsBefore]()
			{
				return ClientProbe->CountAccesses(EPredictedTransformTarget::OriginRead, /*bResimulating*/ false) > OriginReadsBefore
					&& ClientProbe->CountAccesses(EPredictedTransformTarget::DescendantRead, /*bResimulating*/ false) > DescendantReadsBefore;
			}, RegistrationSeconds);
			TestTrue(FString::Printf(TEXT("with the two policies swapped the client read the descendant and the origin read target again within %.1f s\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bReadAgain);
		});

		// The native write policy applies to every native transform write in client predicts,
		// not only the selected target; policy 4 must unwind before the handler records that write.
		It("native policy 4 refuses Verse write", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::WriteTargets))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformWrite"), 4);
			AddExpectedError(TEXT("can't write the native Scene Graph transform"), EAutomationExpectedErrorFlags::Contains, 0);
			const int32 ClientReadsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true);
			const int32 ClientWritesBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ true);
			const int32 ServerWritesBefore = ServerProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ false);
			TickForSeconds(ObservationSeconds);
			const int32 ClientWrites = ClientProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ true) - ClientWritesBefore;
			const int32 ServerWrites = ServerProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ false) - ServerWritesBefore;
			TestTrue(FString::Printf(TEXT("the server kept writing the native target over %.1f s: %d writes"), ObservationSeconds, ServerWrites), ServerWrites > 0);
			TestEqual(FString::Printf(TEXT("the client recorded no write to the native target under native policy 4, its run unwound by the runtime error: %d recorded\n%s"), ClientWrites, *ClientProbe->Dump()), ClientWrites, 0);
			const int32 ClientReads = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true) - ClientReadsBefore;
			TestTrue(FString::Printf(TEXT("the client kept running its handler under native policy 4, each run aborted at the refused write: %d runs\n%s"), ClientReads, *ClientProbe->Dump()), ClientReads > 1);
		});

		// Under policy 2 the refused write is skipped with a warning and the run goes on:
		// the handler's write leaves the client's copy where it was, while the server keeps moving its own.
		// At policy 0 the writes land again.
		It("native policy 2 skips writes", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::WriteTargets))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformWrite"), 2);
			AddExpectedMessagePlain(TEXT("can't write the native Scene Graph transform"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			DrivenForwardWrites = 0;
			DrivenWritesLanded = 0;
			ClientProbe->OnRunEnd = [this](uint64 Frame, bool bResimulating)
			{
				if (bResimulating)
				{
					return;
				}
				// This run's write: the last forward Write access of this frame, recorded as the handler wrote it.
				const FPredictedTransformAccess* Written = nullptr;
				for (int32 Index = ClientProbe->Accesses.Num() - 1; Index >= 0 && Written == nullptr; --Index)
				{
					const FPredictedTransformAccess& Access = ClientProbe->Accesses[Index];
					if (Access.Target == EPredictedTransformTarget::Write && Access.Frame == Frame && !Access.bResimulating)
					{
						Written = &Access;
					}
				}
				if (Written != nullptr)
				{
					++DrivenForwardWrites;
					DrivenWritesLanded += FMath::IsNearlyEqual(ClientWrite->GetGlobalFTransform().GetLocation().X, Written->X, 0.01) ? 1 : 0;
				}
			};
			TickForSeconds(ObservationSeconds);
			AddInfo(FString::Printf(TEXT("%.1f s under native policy 2: %d forward writes, %d of them landed on the client's copy"), ObservationSeconds, DrivenForwardWrites, DrivenWritesLanded));
			TestTrue(FString::Printf(TEXT("the client handler kept writing the native target over %.1f s: %d forward writes\n%s"), ObservationSeconds, DrivenForwardWrites, *ClientProbe->Dump()), DrivenForwardWrites > 0);
			TestEqual(FString::Printf(TEXT("no forward write landed on the client's copy of the native target: %d of %d did\n%s"), DrivenWritesLanded, DrivenForwardWrites, *ClientProbe->Dump()), DrivenWritesLanded, 0);

			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformWrite"), 0);
			DrivenForwardWrites = 0;
			DrivenWritesLanded = 0;
			TickForSeconds(ObservationSeconds);
			ClientProbe->OnRunEnd = nullptr;
			TestTrue(FString::Printf(TEXT("with the policy at 0 every forward write lands on the client's copy again: %d of %d did\n%s"), DrivenWritesLanded, DrivenForwardWrites, *ClientProbe->Dump()), DrivenForwardWrites > 0 && DrivenWritesLanded == DrivenForwardWrites);
		});

		// Under policy 3 the refused write aborts the client's run, so nothing after the write in the handler runs,
		// and the run raises no error: the client keeps running its handler, as the read before the write shows.
		It("native policy 3 aborts the run", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::WriteTargets))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformWrite"), 3);
			AddExpectedMessagePlain(TEXT("can't write the native Scene Graph transform"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			const int32 ClientReadsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false);
			const int32 ClientWritesBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ true);
			const int32 ServerWritesBefore = ServerProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ false);
			TickForSeconds(ObservationSeconds);
			const int32 ClientReads = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) - ClientReadsBefore;
			const int32 ClientWrites = ClientProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ true) - ClientWritesBefore;
			const int32 ServerWrites = ServerProbe->CountAccesses(EPredictedTransformTarget::Write, /*bResimulating*/ false) - ServerWritesBefore;
			TestTrue(FString::Printf(TEXT("the server kept writing the native target over %.1f s: %d writes"), ObservationSeconds, ServerWrites), ServerWrites > 0);
			TestTrue(FString::Printf(TEXT("the client kept running its handler over %.1f s, no circuit breaker tripped: %d reads"), ObservationSeconds, ClientReads), ClientReads > 0);
			TestEqual(FString::Printf(TEXT("the client recorded no write to the native target, each run aborted at the write: %d recorded\n%s"), ClientWrites, *ClientProbe->Dump()), ClientWrites, 0);
		});

		// The same refusal when the handler writes through the C++ native and the Scene Graph API:
		// the policy sits in the native setter, where a write on behalf of <predicts> code arrives from any path.
		It("native policy 4 refuses native write", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::WriteTargets | EProbeWorlds::NativeWrites))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.TransformWrite"), 4);
			AddExpectedError(TEXT("can't write the native Scene Graph transform"), EAutomationExpectedErrorFlags::Contains, 0);
			const int32 ClientReadsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true);
			const int32 ClientWritesBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::NativeWrite, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::NativeWrite, /*bResimulating*/ true);
			const int32 ServerWritesBefore = ServerProbe->CountAccesses(EPredictedTransformTarget::NativeWrite, /*bResimulating*/ false);
			TickForSeconds(ObservationSeconds);
			const int32 ClientWrites = ClientProbe->CountAccesses(EPredictedTransformTarget::NativeWrite, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::NativeWrite, /*bResimulating*/ true) - ClientWritesBefore;
			const int32 ServerWrites = ServerProbe->CountAccesses(EPredictedTransformTarget::NativeWrite, /*bResimulating*/ false) - ServerWritesBefore;
			TestTrue(FString::Printf(TEXT("the server kept writing the native target natively over %.1f s: %d writes"), ObservationSeconds, ServerWrites), ServerWrites > 0);
			TestEqual(FString::Printf(TEXT("the client recorded no native write to the native target under native policy 4, its run unwound by the runtime error: %d recorded\n%s"), ClientWrites, *ClientProbe->Dump()), ClientWrites, 0);
			const int32 ClientReads = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true) - ClientReadsBefore;
			TestTrue(FString::Printf(TEXT("the client kept running its handler under native policy 4, each run aborted at the refused write: %d runs\n%s"), ClientReads, *ClientProbe->Dump()), ClientReads > 1);
		});

		// A transform that follows an entity origin, read under policy 4, as a project that refuses those reads sets it:
		// the read raises a Verse runtime error.
		// The server, where nothing is refused, keeps reading it.
		It("origin read is refused", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 4);
			AddExpectedError(TEXT("can't read the transform"), EAutomationExpectedErrorFlags::Contains, 0);
			const int32 ClientRunsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true);
			ExposeOriginRead();
			const bool bServerReads = TickUntilWithin([this]() { return ServerProbe->CountAccesses(EPredictedTransformTarget::OriginRead, /*bResimulating*/ false) > 0; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the server handler read the origin read target within %.1f s of exposing it\n%s"), RegistrationSeconds, *ServerProbe->Dump()), bServerReads))
			{
				return;
			}
			const int32 ServerReadsBefore = ServerProbe->CountAccesses(EPredictedTransformTarget::OriginRead, /*bResimulating*/ false);
			TickForSeconds(ObservationSeconds);
			const int32 ServerReads = ServerProbe->CountAccesses(EPredictedTransformTarget::OriginRead, /*bResimulating*/ false) - ServerReadsBefore;
			const int32 ClientReads = ClientProbe->CountAccesses(EPredictedTransformTarget::OriginRead, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::OriginRead, /*bResimulating*/ true);
			TestTrue(FString::Printf(TEXT("the server kept reading the origin read target over %.1f s: %d reads"), ObservationSeconds, ServerReads), ServerReads > 0);
			TestEqual(FString::Printf(TEXT("the client recorded no read of the origin read target, its run unwound by the runtime error: %d recorded\n%s"), ClientReads, *ClientProbe->Dump()), ClientReads, 0);
			const int32 ClientRuns = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true) - ClientRunsBefore;
			TestTrue(FString::Printf(TEXT("the client kept running its handler after the target was exposed, each run aborted at the refused read: %d runs\n%s"), ClientRuns, *ClientProbe->Dump()), ClientRuns > 1);
		});

		// The same refusal for a client <predicts> write to a transform that follows an origin, made without reading it:
		// the server's write lands, the client's run unwinds at the write,
		// and a refused write does not get the target tracked.
		It("origin write is refused", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::OriginWriteTarget))
			{
				return;
			}
			AddExpectedError(TEXT("can't write the transform"), EAutomationExpectedErrorFlags::Contains, 0);
			const int32 ClientRunsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true);
			ServerProbe->OriginWriteEntity = ServerOriginWrite;
			ClientProbe->OriginWriteEntity = ClientOriginWrite->GetEntity();
			const bool bServerWrote = TickUntilWithin([this]() { return ServerProbe->CountAccesses(EPredictedTransformTarget::OriginWrite, /*bResimulating*/ false) > 0; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the server handler wrote the origin write target within %.1f s of exposing it\n%s"), RegistrationSeconds, *ServerProbe->Dump()), bServerWrote))
			{
				return;
			}
			const double ServerX = ServerOriginWrite->GetComponentByType<verse::transform_component>()->GetGlobalFTransform().GetLocation().X;
			TestTrue(FString::Printf(TEXT("the server's write landed: the target sits at X %.0f, got %.1f"), OriginWriteX, ServerX), FMath::IsNearlyEqual(ServerX, OriginWriteX, 1.0));
			TickForSeconds(ObservationSeconds);
			const int32 ClientWrites = ClientProbe->CountAccesses(EPredictedTransformTarget::OriginWrite, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::OriginWrite, /*bResimulating*/ true);
			TestEqual(FString::Printf(TEXT("the client recorded no write to the origin write target, its run unwound by the runtime error: %d recorded\n%s"), ClientWrites, *ClientProbe->Dump()), ClientWrites, 0);
			TestFalse(TEXT("a refused write does not get the origin write target tracked on the client"), IsTrackedOnClient(ClientOriginWrite));
			const int32 ClientRuns = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true) - ClientRunsBefore;
			TestTrue(FString::Printf(TEXT("the client kept running its handler after the target was exposed, each run aborted at the refused write: %d runs\n%s"), ClientRuns, *ClientProbe->Dump()), ClientRuns > 1);
		});

		// A native read on behalf of <predicts> code, through the Scene Graph API rather than the Verse getter,
		// meets the same gate in the healing getter: under policy 4 the client's run unwinds at the read, the server keeps reading.
		It("native origin read is refused", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 4);
			AddExpectedError(TEXT("can't read the transform"), EAutomationExpectedErrorFlags::Contains, 0);
			const int32 ClientRunsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true);
			ServerProbe->bOriginNativeReadExposed = true;
			ClientProbe->bOriginNativeReadExposed = true;
			const bool bServerReads = TickUntilWithin([this]() { return ServerProbe->CountAccesses(EPredictedTransformTarget::OriginNativeRead, /*bResimulating*/ false) > 0; }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the server handler read the origin read target natively within %.1f s of exposing it\n%s"), RegistrationSeconds, *ServerProbe->Dump()), bServerReads))
			{
				return;
			}
			TickForSeconds(ObservationSeconds);
			const int32 ClientReads = ClientProbe->CountAccesses(EPredictedTransformTarget::OriginNativeRead, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::OriginNativeRead, /*bResimulating*/ true);
			TestEqual(FString::Printf(TEXT("the client recorded no native read of the origin read target, its run unwound by the runtime error: %d recorded\n%s"), ClientReads, *ClientProbe->Dump()), ClientReads, 0);
			const int32 ClientRuns = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true) - ClientRunsBefore;
			TestTrue(FString::Printf(TEXT("the client kept running its handler after the target was exposed, each run aborted at the refused native read: %d runs\n%s"), ClientRuns, *ClientProbe->Dump()), ClientRuns > 1);
		});

		// The refusal reaches the descendants, whose globals compose over the same origin.
		// The server gives the descendant parent an origin at its own place,
		// so nothing moves and only the origin change reaches the client,
		// where the descendant's reads abort the run under policy 3, until the server resets the origin.
		// The policy refusing, nothing of the origin is recorded, so a replay judges every frame by the origin in place:
		// a frame from before the origin reached the client is refused too.
		It("read refusal follows the origin", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::IdentityOrigin))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 3);
			AddExpectedMessagePlain(TEXT("can't read the transform"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			CallOn(Fixture.ServerContext.World, [this]()
			{
				ServerProbe->SetOriginEntity(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerDescendantParent), TNonNullPtr<verse::entity>(ServerIdentityOrigin));
			});
			const bool bOriginLanded = TickUntilWithin([this]() { return verse::transform_component::GetOriginParentEntity(ClientDescendantParent->GetEntity()) == ClientIdentityOrigin; }, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("the descendant parent's origin landed on the client within %.0f s"), MaxSetupSeconds), bOriginLanded))
			{
				return;
			}
			const int32 ClientReadsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false);
			// The capture of the frame after this one may have been taken before the origin landed: every later one was taken under it.
			const uint64 FirstFrameUnderOrigin = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 2;
			const int32 From = ClientProbe->Accesses.Num();
			TickForSeconds(ObservationSeconds);
			const int32 ClientReads = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) - ClientReadsBefore;
			int32 ForwardReads = 0;
			int32 ResimulatedReadsUnderOrigin = 0;
			int32 ResimulatedReadsBeforeOrigin = 0;
			int32 ResimulatedRunsBeforeOrigin = 0;
			for (int32 Index = From; Index < ClientProbe->Accesses.Num(); ++Index)
			{
				const FPredictedTransformAccess& Access = ClientProbe->Accesses[Index];
				if (Access.Target == EPredictedTransformTarget::DescendantRead)
				{
					ForwardReads += Access.bResimulating ? 0 : 1;
					ResimulatedReadsUnderOrigin += (Access.bResimulating && Access.Frame >= FirstFrameUnderOrigin) ? 1 : 0;
					ResimulatedReadsBeforeOrigin += (Access.bResimulating && Access.Frame < FirstFrameUnderOrigin) ? 1 : 0;
				}
				// The read target is read first in every run, before the run aborts at the descendant.
				ResimulatedRunsBeforeOrigin += (Access.Target == EPredictedTransformTarget::Read && Access.bResimulating && Access.Frame < FirstFrameUnderOrigin) ? 1 : 0;
			}
			TestTrue(FString::Printf(TEXT("at least one replay reached a frame from before the origin reached the client, behind frame %llu: %d replayed runs there"), (unsigned long long)FirstFrameUnderOrigin, ResimulatedRunsBeforeOrigin),
				ResimulatedRunsBeforeOrigin >= 1);
			TestEqual(FString::Printf(TEXT("the client recorded no replayed read of the descendant in a frame from before the origin reached the client either, behind frame %llu, the replay judging it by the origin in place: %d recorded\n%s"),
				(unsigned long long)FirstFrameUnderOrigin, ResimulatedReadsBeforeOrigin, *ClientProbe->Dump()), ResimulatedReadsBeforeOrigin, 0);
			TestTrue(FString::Printf(TEXT("the client kept running its handler over %.1f s, no circuit breaker tripped: %d reads of the read target"), ObservationSeconds, ClientReads), ClientReads > 0);
			TestEqual(FString::Printf(TEXT("the client recorded no forward read of the descendant under the origin, each run aborted at the read: %d recorded\n%s"), ForwardReads, *ClientProbe->Dump()), ForwardReads, 0);
			TestEqual(FString::Printf(TEXT("the client recorded no replayed read of the descendant in a frame under the origin, from frame %llu on, each run aborted at the read: %d recorded\n%s"),
				(unsigned long long)FirstFrameUnderOrigin, ResimulatedReadsUnderOrigin, *ClientProbe->Dump()), ResimulatedReadsUnderOrigin, 0);
			// Forward reads only, counted right before the reset, so the resume is judged on forward reads alone.
			const int32 ForwardDescendantReadsBeforeReset = ClientProbe->CountAccesses(EPredictedTransformTarget::DescendantRead, /*bResimulating*/ false);
			CallOn(Fixture.ServerContext.World, [this]()
			{
				UE::SceneGraphAPI::ResetTransformOrigin(ServerDescendantParent);
			});
			const bool bReadsResumed = TickUntilWithin([this, ForwardDescendantReadsBeforeReset]() { return ClientProbe->CountAccesses(EPredictedTransformTarget::DescendantRead, /*bResimulating*/ false) > ForwardDescendantReadsBeforeReset; }, MaxSetupSeconds);
			TestTrue(FString::Printf(TEXT("the client read the descendant again within %.0f s of the server resetting the origin\n%s"), MaxSetupSeconds, *ClientProbe->Dump()), bReadsResumed);
		});

		// The same origin change made on the client copy alone, as a client's own code makes it:
		// no rep notify forces the descendant parent's update and nothing moves,
		// so the change of what may be read must reach the descendant by itself.
		It("local origin change reaches the descendant", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::IdentityOrigin))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 3);
			AddExpectedMessagePlain(TEXT("can't read the transform"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			CallOn(Fixture.ClientContext.World, [this]()
			{
				ClientProbe->SetOriginEntity(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ClientDescendantParent->GetEntity()), TNonNullPtr<verse::entity>(ClientIdentityOrigin));
			});
			if (!TestTrue(TEXT("the descendant parent follows the identity origin on the client"), verse::transform_component::GetOriginParentEntity(ClientDescendantParent->GetEntity()) == ClientIdentityOrigin))
			{
				return;
			}
			const int32 ClientReadsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false);
			const int32 DescendantReadsBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::DescendantRead, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::DescendantRead, /*bResimulating*/ true);
			TickForSeconds(ObservationSeconds);
			const int32 ClientReads = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false) - ClientReadsBefore;
			const int32 DescendantReads = ClientProbe->CountAccesses(EPredictedTransformTarget::DescendantRead, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::DescendantRead, /*bResimulating*/ true) - DescendantReadsBefore;
			TestTrue(FString::Printf(TEXT("the client kept running its handler over %.1f s, no circuit breaker tripped: %d reads of the read target"), ObservationSeconds, ClientReads), ClientReads > 0);
			TestEqual(FString::Printf(TEXT("the client recorded no read of the descendant under the client-set origin, each run aborted at the read: %d recorded\n%s"), DescendantReads, *ClientProbe->Dump()), DescendantReads, 0);
		});

		// A sound's Play carries <predicts> and moves its audio component to its entity.
		// Where a sound is heard is presentation, not a read by predicted code,
		// so no policy refuses it under an origin, where policy 4 refuses a predicted read with a runtime error:
		// the client's handler plays the sound in every forward run, its circuit breaker untripped.
		It("sound plays under an origin", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.OriginTransformRead"), 4);
			if (!GiveSoundAndPlayItOnTheClient(ServerOriginRead, ClientOriginRead))
			{
				return;
			}
			TickForSeconds(ObservationSeconds);
			const int32 ClientPlays = ClientProbe->CountAccesses(EPredictedTransformTarget::SoundPlay, /*bResimulating*/ false);
			TestTrue(FString::Printf(TEXT("the client played the sound under the origin in its forward runs over %.1f s, no circuit breaker tripped at the first: %d plays\n%s"), ObservationSeconds, ClientPlays, *ClientProbe->Dump()), ClientPlays > 1);
		});

		// The same play on a free entity, where nothing refuses a predicted read and a read gets the transform tracked:
		// a rewind would then restore a transform predicted code never read.
		// Nothing else reads the late read target here, so only the play could get it tracked.
		It("sound play tracks no transform", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			if (!GiveSoundAndPlayItOnTheClient(ServerLateRead, ClientLateRead))
			{
				return;
			}
			TickForSeconds(ObservationSeconds);
			const int32 ClientPlays = ClientProbe->CountAccesses(EPredictedTransformTarget::SoundPlay, /*bResimulating*/ false);
			TestTrue(FString::Printf(TEXT("the client played the sound in its forward runs over %.1f s: %d plays\n%s"), ObservationSeconds, ClientPlays, *ClientProbe->Dump()), ClientPlays > 1);
			TestFalse(FString::Printf(TEXT("%.1f s of plays left the sound's entity untracked on the client"), ObservationSeconds), IsTrackedOnClient(ClientLateRead));
		});

		// A bounds query made on behalf of <predicts> code asks whether its mesh is drawn away from its transform.
		// Asked of the transform, that is a predicted read, and a read gets the transform tracked.
		// A rewind would then restore a transform predicted code never read.
		// Nothing else reads the late read target here, so only the query could get it tracked.
		It("bounds query tracks no transform", [this]()
		{
			// Not in this stream: mesh_component::GetBoundedGlobalBox answers from the transform, read through the gated getter.
			// A <predicts> bounds query is then a predicted read of the transform, and tracking it is right.
			AddInfo(TEXT("skipped: the global bounds are answered from the transform here, so a <predicts> bounds query reads it and tracks it"));
		});

		// A write predicted code makes a single time, at one heartbeat count on the server
		// and on the client alike, to a target the server then moves on its own.
		// The first write is what gets the target tracked, so it lands before the target's source exists,
		// and it must still make the target the replay's, so the server's later move goes through a replay.
		// Replays only on a judged divergence here,
		// so a declined landing cannot hide behind the per-frame replays of the always-resim cvar.
		// The variable frame's own replays re-run the write once the target is tracked,
		// so only Fixed Tick can show an unmarked first write.
		It("one-shot write corrected by replay", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::OneShotWriteTarget))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.ResimAlways"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
			// One Read access per handler run: the server must still be short of the heartbeat the write happens at.
			const int32 ServerRuns = ServerProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false);
			if (!TestTrue(FString::Printf(TEXT("the server is short of the one-shot write's heartbeat %d after setup: %d runs"), OneShotWriteHeartbeat, ServerRuns), ServerRuns < OneShotWriteHeartbeat))
			{
				return;
			}
			const bool bWritten = TickUntilWithin([this]()
			{
				return ServerProbe->CountAccesses(EPredictedTransformTarget::OneShotWrite, /*bResimulating*/ false) >= 1
					&& ClientProbe->CountAccesses(EPredictedTransformTarget::OneShotWrite, /*bResimulating*/ false) + ClientProbe->CountAccesses(EPredictedTransformTarget::OneShotWrite, /*bResimulating*/ true) >= 1
					&& IsTrackedOnClient(ClientOneShotWrite);
			}, OneShotWriteSeconds);
			if (!TestTrue(FString::Printf(TEXT("both sides made the one-shot write and the client tracks its target within %.0f s (server %d, client %d forward %d replayed, %s; runs so far: server %d, client %d)\nserver:\n%s\nclient:\n%s"), OneShotWriteSeconds,
				ServerProbe->CountAccesses(EPredictedTransformTarget::OneShotWrite, /*bResimulating*/ false), ClientProbe->CountAccesses(EPredictedTransformTarget::OneShotWrite, /*bResimulating*/ false), ClientProbe->CountAccesses(EPredictedTransformTarget::OneShotWrite, /*bResimulating*/ true),
				IsTrackedOnClient(ClientOneShotWrite) ? TEXT("tracked") : TEXT("untracked"),
				ServerProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false), ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ false),
				*ServerProbe->Dump(12), *ClientProbe->Dump(12)), bWritten))
			{
				return;
			}
			verse::transform_component* ServerTargetTransform = ServerOneShotWrite->GetComponentByType<verse::transform_component>();
			const double WrittenX = ServerTargetTransform->GetGlobalFTransform().GetLocation().X;

			// Let the write's own landing settle, then move the target on the server:
			// nothing predicted on the client knows of this move.
			TickForSeconds(RegistrationSeconds);
			FTransform Nudged = ServerTargetTransform->GetLocalFTransform();
			Nudged.AddToTranslation(FVector(ServerNudgeX, 0.0, 0.0));
			ServerTargetTransform->SetLocalFTransform(Nudged);
			ResimReportHandle = UE::Cadence::Reports::OnResim().AddLambda([this](const FCadenceResimReport& Report)
			{
				for (const FCadenceHeadCorrection& Correction : Report.HeadCorrections)
				{
					if (Correction.Object == ClientOneShotWrite)
					{
						OneShotHeadCorrectionCm = FMath::Max(OneShotHeadCorrectionCm, Correction.PosCm);
					}
				}
			});
			TickForSeconds(ObservationSeconds);
			UE::Cadence::Reports::OnResim().Remove(ResimReportHandle);
			ResimReportHandle.Reset();

			const double ServerX = ServerTargetTransform->GetGlobalFTransform().GetLocation().X;
			const double ClientX = ClientOneShotWrite->GetGlobalFTransform().GetLocation().X;
			AddInfo(FString::Printf(TEXT("the write left the target at X %.1f; %.1f s after the server's %.0f-unit move: server X %.1f, client X %.1f, the largest head correction a resim reported for the target %.1f units"),
				WrittenX, ObservationSeconds, ServerNudgeX, ServerX, ClientX, OneShotHeadCorrectionCm));
			TestTrue(FString::Printf(TEXT("the one-shot write put the target at X %.0f: got %.1f"), OneShotWriteX, WrittenX), FMath::IsNearlyEqual(WrittenX, OneShotWriteX, 1.0));
			TestTrue(FString::Printf(TEXT("a replay carried the server's %.0f-unit move: the largest head correction a resim reported for the target is %.1f units, within %.0f of it\n%s"), ServerNudgeX, OneShotHeadCorrectionCm, NudgeTolerance, *ClientProbe->Dump()),
				OneShotHeadCorrectionCm >= ServerNudgeX - NudgeTolerance);
			TestTrue(FString::Printf(TEXT("the client's target converged on the server's within %.0f units: client X %.1f, server X %.1f"), NudgeTolerance, ClientX, ServerX), FMath::Abs(ClientX - ServerX) <= NudgeTolerance);
		});

		// A server-driven target that lands once per step, read while it is played back,
		// the variable frame aligning every landed slot.
		// Between two landings the target's slots hold no server state,
		// and what the client captured there is the landing that had arrived by then,
		// one lead behind the landed history a replay plays back.
		// Nothing in a replay may move such a target backwards:
		// a read lower than the previous one is that older capture put back.
		It("replayed reads never step back", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			StartMoving(ServerRead, ClientRead, MoverStepSeconds);
			ObserveForSeconds(RegistrationSeconds);
			const int32 From = ClientProbe->Accesses.Num();
			ObserveForSeconds(ObservationSeconds);

			int32 ClimbingPasses = 0;
			FString DipSummary;
			const int32 Dips = CountResimulatedDips(EPredictedTransformTarget::Read, From, ClimbingPasses, DipSummary);
			AddInfo(FString::Printf(TEXT("%.1f s of a mover stepping every %.1f s: %d replayed passes crossed a step, %d dips%s"), ObservationSeconds, MoverStepSeconds, ClimbingPasses, Dips, *DipSummary));
			TestTrue(FString::Printf(TEXT("at least one resimulation replayed reads across a step within %.1f s, got %d\n%s"), ObservationSeconds, ClimbingPasses, *ClientProbe->Dump()), ClimbingPasses >= 1);
			TestEqual(FString::Printf(TEXT("no replayed read of the stepping target fell below the read before it: %d did%s\n%s"), Dips, *DipSummary, *ClientProbe->Dump(80)), Dips, 0);
		});

		// A replicated target the server leaves alone after one move,
		// which the client's own code then moves by its clock each tick:
		// local code outside the replay, as a keyframed mover placed from server time on both sides is.
		// A replay plays the target's landed history back and must hand the head back to that code.
		// Nothing else can move the copy backwards: a fall is a replay restoring the landing at the live slot.
		It("local motion survives a replay", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::None))
			{
				return;
			}
			// A ring deep enough to record the landing's frame, then one landing:
			// the server moves the target once and never again.
			ObserveForSeconds(RegistrationSeconds);
			verse::transform_component* ServerTargetTransform = ServerRead->GetComponentByType<verse::transform_component>();
			FTransform Nudged = ServerTargetTransform->GetLocalFTransform();
			Nudged.AddToTranslation(FVector(ServerNudgeX, 0.0, 0.0));
			ServerTargetTransform->SetLocalFTransform(Nudged);
			const bool bLanded = ObserveUntilWithin([this]() { return IsTrackedOnClient(ClientRead) && HasLandedSlot(ClientRead); }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client tracks the read target and recorded the server's %.0f-unit move as a landing within %.1f s (tracked %s, X %.1f)\n%s"), ServerNudgeX, RegistrationSeconds,
				IsTrackedOnClient(ClientRead) ? TEXT("yes") : TEXT("no"), ClientRead->GetLocalFTransform().GetLocation().X, *ClientProbe->Dump()), bLanded))
			{
				return;
			}

			// Long enough for the late corrections to rewind past the landing:
			// a replay that holds it is what can put it on the live slot.
			StartMovingLocally(ClientRead);
			const double LocalSeconds = 2.0 * ObservationSeconds;
			const int32 ResimulatedBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true);
			ObserveForSeconds(LocalSeconds);
			const int32 Resimulated = ClientProbe->CountAccesses(EPredictedTransformTarget::Read, /*bResimulating*/ true) - ResimulatedBefore;
			AddInfo(FString::Printf(TEXT("%.1f s of local motion from X %.1f: %d replayed reads of the target, %d falls%s, the copy now at %.1f"),
				LocalSeconds, LocalMover.StartX, Resimulated, LocalMover.Falls, *LocalMover.FallSummary, ClientRead->GetLocalFTransform().GetLocation().X));
			TestTrue(FString::Printf(TEXT("resimulations replayed reads of the target during the %.1f s, got %d\n%s"), LocalSeconds, Resimulated, *ClientProbe->Dump()), Resimulated > 0);
			TestEqual(FString::Printf(TEXT("the client's copy never fell below where its own code placed it: %d falls%s\n%s"), LocalMover.Falls, *LocalMover.FallSummary, *ClientProbe->Dump(60)), LocalMover.Falls, 0);
		});

		// Nothing corrects the unreplicated target, so the only thing
		// that could move it between two forward runs is a replay re-applying its writes onto head state,
		// which a restored rewind slot prevents.
		// The variable frame's alignment step,
		// which re-runs the handler for the fraction of a frame before the rewind slot,
		// puts the client-predicted state back afterwards.
		// Each forward run therefore advances the target by exactly the motion of the delta time it was handed.
		It("replay adds no write step", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::WriteTargets))
			{
				return;
			}
			TickForSeconds(RegistrationSeconds);
			const int32 From = ClientProbe->Accesses.Num();
			const int32 ResimulatedBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::UnreplicatedWrite, /*bResimulating*/ true);
			ObserveForSeconds(ObservationSeconds);

			int32 Steps = 0;
			FString WrongSummary;
			const int32 Wrong = CountForwardStepsOff(EPredictedTransformTarget::UnreplicatedWrite, From, WriteSpeedX, WriteStepTolerance, Steps, WrongSummary);
			AddInfo(FString::Printf(TEXT("%d forward runs over %.1f s, %d off%s"), Steps, ObservationSeconds, Wrong, *WrongSummary));
			TestTrue(FString::Printf(TEXT("the client replayed the write during the window\n%s"), *ClientProbe->Dump()), ClientProbe->CountAccesses(EPredictedTransformTarget::UnreplicatedWrite, /*bResimulating*/ true) > ResimulatedBefore);
			TestTrue(FString::Printf(TEXT("forward runs of writes were recorded over %.1f s, got %d"), ObservationSeconds, Steps), Steps >= 1);
			TestEqual(FString::Printf(TEXT("every forward run advanced the unreplicated target by the motion of its own delta time, nothing more: %d of %d did not%s\n%s"), Wrong, Steps, *WrongSummary, *ClientProbe->Dump(120)), Wrong, 0);
		});

		// Nothing corrects the scale write target, so the only thing
		// that could change its scale between two forward runs is a replay re-applying its writes onto head state,
		// which a restored rewind slot prevents.
		// Each forward run therefore grows the target by exactly the growth of the delta time it was handed.
		It("replay adds no scale step", [this]()
		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;
			if (!SetUpWorlds(EProbeWorlds::ScaleWriteTarget))
			{
				return;
			}
			TickForSeconds(RegistrationSeconds);
			const int32 From = ClientProbe->Accesses.Num();
			const int32 ResimulatedBefore = ClientProbe->CountAccesses(EPredictedTransformTarget::ScaleWrite, /*bResimulating*/ true);
			ObserveForSeconds(ObservationSeconds);

			int32 Steps = 0;
			FString WrongSummary;
			const int32 Wrong = CountForwardStepsOff(EPredictedTransformTarget::ScaleWrite, From, ScaleSpeed, ScaleStepTolerance, Steps, WrongSummary);
			AddInfo(FString::Printf(TEXT("%d forward runs over %.1f s, %d off%s, the client's scale now %s"), Steps, ObservationSeconds, Wrong, *WrongSummary, *ClientScaleWrite->GetLocalFTransform().GetScale3D().ToString()));
			TestTrue(FString::Printf(TEXT("the client tracks the scale write target\n%s"), *ClientProbe->Dump()), IsTrackedOnClient(ClientScaleWrite));
			TestTrue(FString::Printf(TEXT("the client replayed the scale write during the window\n%s"), *ClientProbe->Dump()), ClientProbe->CountAccesses(EPredictedTransformTarget::ScaleWrite, /*bResimulating*/ true) > ResimulatedBefore);
			TestTrue(FString::Printf(TEXT("forward runs of scale writes were recorded over %.1f s, got %d"), ObservationSeconds, Steps), Steps >= 1);
			TestEqual(FString::Printf(TEXT("every forward run grew the target by the growth of its own delta time, nothing more: %d of %d did not%s\n%s"), Wrong, Steps, *WrongSummary, *ClientProbe->Dump(120)), Wrong, 0);
		});

		// A replay that restarts the predicted write from a restored slot writes at or below the head value.
		// One that re-applies it onto head state writes past it.
		// The replication snap at the start of each client frame erases
		// that overshoot before the forward run, so the forward sequence alone cannot see it.
		It("replayed write starts behind the head", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::WriteTargets))
			{
				return;
			}
			// Real replays only: an aligned-and-skipped resim would leave only the alignment step's writes to judge.
			Fixture.CVars.SetInt(TEXT("cadence.Resim.SkipWithinCm"), 0);
			// Settle: the registration a write should cause,
			// and the first correction aligning the client's target with the server's.
			ObserveForSeconds(RegistrationSeconds + ObservationSeconds);
			const int32 From = ClientProbe->Accesses.Num();
			ObserveForSeconds(ObservationSeconds);

			const TArray<FResimPass> Passes = ResimPasses(EPredictedTransformTarget::Write, From);
			FString Summary;
			const int32 PastHead = CountPassesNotBehindHead(Passes, /*bStrictly*/ false, Summary);
			TestTrue(FString::Printf(TEXT("at least one resimulation replayed the write within %.1f s, got %d\n%s"), ObservationSeconds, Passes.Num(), *ClientProbe->Dump()), Passes.Num() >= 1);
			TestEqual(FString::Printf(TEXT("every resimulation starts its replayed writes at or below the value the last forward run wrote: %d of %d started past it; %s\n%s"), PastHead, Passes.Num(), *Summary, *ClientProbe->Dump()), PastHead, 0);
		});

		// Both sides move the write target with predicted writes, so the client's copy is the replay's to recompute:
		// a received transform is claimed, never applied at the head, and only a resimulation can carry what it holds.
		// The handler writes back the scale it read, so nothing predicted knows of the server's change.
		It("server scale reaches a predicted entity", [this]()
		{
			if (!SetUpWorlds(EProbeWorlds::WriteTargets))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
			// A ring behind the target first, so the scale change lands in a recorded slot instead of going to the stock path.
			TickForSeconds(RegistrationSeconds);
			const bool bClaimed = TickUntilWithin([this]() { return IsTrackedOnClient(ClientWrite) && HasLandedSlot(ClientWrite); }, RegistrationSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client tracks the write target and holds a server state for it within %.1f s of settling\n%s"), RegistrationSeconds, *ClientProbe->Dump()), bClaimed))
			{
				return;
			}
			verse::transform_component* ServerTargetTransform = ServerWrite->GetComponentByType<verse::transform_component>();
			ENTITY_TEST_NOT_NULL(TEXT("the server write target's transform component"), ServerTargetTransform);
			FTransform Scaled = ServerTargetTransform->GetLocalFTransform();
			Scaled.SetScale3D(FVector(ServerScale));
			ServerTargetTransform->SetLocalFTransform(Scaled);
			CorrectionReportHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report)
			{
				if (Report.Object == ClientWrite && Report.bAboveThreshold)
				{
					WriteTargetScaleErr = FMath::Max(WriteTargetScaleErr, Report.ScaleErr);
				}
			});

			const bool bReached = TickUntilWithin([this]() { return ClientWrite->GetLocalFTransform().GetScale3D().Equals(FVector(ServerScale), ScaleTolerance); }, ObservationSeconds);
			UE::Cadence::Reports::OnCorrection().Remove(CorrectionReportHandle);
			CorrectionReportHandle.Reset();
			const FVector ServerScaleNow = ServerTargetTransform->GetLocalFTransform().GetScale3D();
			const FVector ClientScaleNow = ClientWrite->GetLocalFTransform().GetScale3D();
			TestTrue(FString::Printf(TEXT("the client judged the server's scale against its prediction: the largest scale error a correction reported for the target is %.3f, within %.2f of %.1f\n%s"), WriteTargetScaleErr, ScaleTolerance, ServerScale - 1.0, *ClientProbe->Dump()),
				FMath::IsNearlyEqual(WriteTargetScaleErr, ServerScale - 1.0, ScaleTolerance));
			TestTrue(FString::Printf(TEXT("the server's target kept the scale %.1f while its handler moved it: %s"), ServerScale, *ServerScaleNow.ToString()), ServerScaleNow.Equals(FVector(ServerScale), ScaleTolerance));
			TestTrue(FString::Printf(TEXT("the client's target took the server's scale %.1f within %.1f s: client %s, server %s\n%s"), ServerScale, ObservationSeconds, *ClientScaleNow.ToString(), *ServerScaleNow.ToString(), *ClientProbe->Dump()), bReached);
		});
	});
}

// A pickup's <predicts> handler sets Collected and hides the pickup in one run, on the false-to-true transition alone.
// The var reaches the client in the Predicts payload and the transform through Iris,
// and under load the transform trails the var.
// The client's state cache then restores Collected = true at the var's frame
// together with the transform that frame held, still visible,
// and the replayed handler, finding Collected already true, never hides the pickup again.
// The unit that collects is server-driven, so the client reads its landed position and collects later than the server,
// and the pickup's transform replication is held off around the collect,
// so the var lands first whatever the network does.
BEGIN_DEFINE_CADENCE_SPEC(FCollectedPickupTests, FTransformSpecBase, "Cadence.SceneGraph.Transform", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;

	// The server entities: a replicated container without a transform, and under it the pickup carrying the probe,
	// the unit, and a bystander placed where no probe target is, so nothing predicts it and no client tracks it.
	verse::entity* ServerContainer = nullptr;
	verse::entity* ServerPickup = nullptr;
	verse::entity* ServerUnit = nullptr;
	verse::entity* ServerBystander = nullptr;
	verse::predicts_transform_probe* ServerProbe = nullptr;
	verse::predicts_transform_probe* ClientProbe = nullptr;
	verse::transform_component* ClientPickupTransform = nullptr;
	verse::transform_component* ClientUnitTransform = nullptr;
	verse::transform_component* ClientBystanderTransform = nullptr;

	// The server clock when the unit set off, unset while it stands.
	TOptional<double> UnitStartSeconds;
	// Forward runs of the client probe's handler.
	int32 ClientForwardRuns = 0;
	// The <predicts> var states the client's state cache judged for the pickup probe since the worlds were set up,
	// the transforms it judged or dropped for the pickup, from Iris or from the <predicts> payload, and those for the bystander.
	TArray<FCadenceCorrectionReport> PickupVarCorrections;
	TArray<FCadenceCorrectionReport> PickupTransformCorrections;
	TArray<FCadenceCorrectionReport> BystanderTransformCorrections;
	FDelegateHandle CorrectionHandle;
	// The one-shot hook that signals the collect event from inside the server's next frame.
	FDelegateHandle CollectSignalHandle;
	/** The server frame the pickup's collect was written in, read inside the server's frame right after the run that collected; unset before it. */
	TOptional<int32> ServerCollectStamp;
	// Whether the pickup's transform was a native field root in the frame of the hide, read before that frame's pass.
	TOptional<bool> RootInHideFrame;
	// The rep index of transform_component's local transform, the property the tests hold back in Iris,
	// resolved by the name the component registers it under.
	uint16 LocalTransformRepIndex = UINT16_MAX;

	static constexpr double MaxSetupSeconds = 5.0;
	// Past the first rewinds after engaging, which reach back to the entities' first frames.
	static constexpr double SettleSeconds = 1.0;
	// How fast the server moves the unit forward, in units per second of the server clock:
	// it passes UnitCollectX within a second.
	static constexpr double UnitSpeedX = 600.0;
	static constexpr double MaxCollectSeconds = 3.0;
	static constexpr double MaxVarSeconds = 2.0;
	// How long the pickup's transform update is held back once the client knows of the collect,
	// a second covering the windows seen under load.
	static constexpr double HoldSeconds = 0.5;
	static constexpr double MaxResumeSeconds = 2.0;
	// A pickup above this Up is showing.
	static constexpr double VisibleAboveUp = -5000.0;
	// The bystander's Y: beyond every Y the probe finds a target by.
	static constexpr double BystanderY = 1200.0;
	// Where the server moves an entity to along X, and where a second write of the same frame moves it.
	static constexpr double MoveX = 300.0;
	static constexpr double SecondMoveX = 600.0;
	static constexpr double MaxLandingSeconds = 2.0;
	// Ticks after a landing, for the resim it queues to replay and the head to settle.
	static constexpr double SettleAfterLandingSeconds = 0.3;
	// Where a late copy of an older write puts the pickup along X: a value neither its start nor the move has.
	static constexpr double HistoryX = 150.0;
	// Where the server moves the pickup out of the client's range along X, four times the default net cull distance.
	static constexpr double OutOfRangeX = 60000.0;
	// The cull has hysteresis, and the way back creates the client's copy again.
	static constexpr double MaxRelevancySeconds = 5.0;
	// How long the client stays owed the hide, a pass running every tick meanwhile.
	static constexpr double OwedSeconds = 0.5;

	// How a child of the container replicates, decided once when its replication starts.
	enum class EChildRelevancy : uint8
	{
		// The replication component first, the transform after:
		// registered without a location, so relevant to every client wherever it stands.
		Always,
		// The transform in place when replication starts: filtered by distance, so a client far from it drops its copy.
		Spatial,
	};

	// Server and one client under Cadence.
	// The server has a replicated container without a transform, so nothing here is tracked by accident,
	// and under it the pickup, carrying a transform and the probe told to collect its own entity, and the unit the tests move.
	// A Spatial pickup has the client's view parked at the origin, where it stands.
	bool SetUpWorlds(EChildRelevancy PickupRelevancy = EChildRelevancy::Always)
	{
		ServerContainer = nullptr;
		ServerPickup = nullptr;
		ServerUnit = nullptr;
		ServerBystander = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		ClientPickupTransform = nullptr;
		ClientUnitTransform = nullptr;
		ClientBystanderTransform = nullptr;
		UnitStartSeconds.Reset();
		RootInHideFrame.Reset();
		ClientForwardRuns = 0;
		PickupVarCorrections.Reset();
		PickupTransformCorrections.Reset();
		BystanderTransformCorrections.Reset();

		if (!SetUpFixture(SetupNetTests))
		{
			return false;
		}
		Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
		// The payload carries the transform of a handler's write,
		// on by default and pinned since every test here relies on it.
		Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.ReplicateTransformAlongPayload"), 1);
		if (PickupRelevancy == EChildRelevancy::Spatial)
		{
			Fixture.TestWorld->MovePlayerToLocation(Fixture.ClientId, FVector::ZeroVector);
		}

		{
			using namespace UE::CadenceSceneGraphTests::PredictedTransformTargets;

			// Predicts reads GWorld to tell server from client, and the probe is a server object.
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);

			verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
			if (!TestNotNull(TEXT("Fixture setup: server simulation entity"), ServerSim))
			{
				return false;
			}
			ServerContainer = FEntityAutomationAccess::CreateEntity(ServerSim);
			if (!TestNotNull(TEXT("Fixture setup: container entity"), ServerContainer))
			{
				return false;
			}
			UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerContainer);
			// The pickup at the container's origin, the unit at the Y the probe finds it by, the bystander beyond,
			// all replicated with a transform.
			ServerPickup = CreateChild(ServerContainer, 0.0, PickupRelevancy);
			ServerUnit = CreateChild(ServerContainer, UnitY, EChildRelevancy::Always);
			ServerBystander = CreateChild(ServerContainer, BystanderY, EChildRelevancy::Always);
			if (!TestTrue(TEXT("Fixture setup: the pickup, the unit and the bystander"), ServerPickup != nullptr && ServerUnit != nullptr && ServerBystander != nullptr))
			{
				return false;
			}
			// The probe on the pickup: the client owns the object its replicated <predicts> handler's Self resolves to,
			// and with it the pickup's transform the client's state cache tracks and rewinds.
			ServerProbe = ServerPickup->CreateComponentNative<verse::predicts_transform_probe>();
			if (!TestNotNull(TEXT("Fixture setup: predicts_transform_probe"), ServerProbe))
			{
				return false;
			}
		}
		// Before Predicts first carries the probe's vars to the client,
		// so the client's copy is a pickup from its first run.
		CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetCollectsSelf(verse::FExecutionContext::GetActiveContext(), true); });

		const bool bEngaged = TickUntilWithin([this]()
		{
			return UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World) != nullptr && UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World) != nullptr;
		}, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: Cadence engaged on the server and the client within %.0f s"), MaxSetupSeconds), bEngaged))
		{
			return false;
		}

		CorrectionHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report)
		{
			if (Report.Object == nullptr || Report.World != Fixture.ClientContext.World)
			{
				return;
			}
			if (Report.bOpaque && Report.Object == ClientProbe)
			{
				PickupVarCorrections.Add(Report);
			}
			else if (!Report.bOpaque && Report.Object == ClientPickupTransform)
			{
				PickupTransformCorrections.Add(Report);
			}
			else if (!Report.bOpaque && Report.Object == ClientBystanderTransform)
			{
				BystanderTransformCorrections.Add(Report);
			}
		});

		// Every entity must replicate, Predicts must deliver the handler (batched every 0.1 s),
		// the client must have run it,
		// and the state cache must track the pickup's transform through the handler's owner.
		const bool bClientReady = TickUntilWithin([this]()
		{
			FindClientObjects();
			const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			return ClientProbe != nullptr && ClientPickupTransform != nullptr && ClientUnitTransform != nullptr && ClientBystanderTransform != nullptr && ClientForwardRuns > 0
				&& StateCache != nullptr && StateCache->IsTracked(ClientPickupTransform);
		}, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client has the pickup, its probe, the unit and the bystander, ran the <predicts> handler and tracks the pickup's transform within %.0f s (%d forward runs)\n%s"),
			MaxSetupSeconds, ClientForwardRuns, ClientProbe ? *ClientProbe->Dump() : TEXT("<no client probe>")), bClientReady))
		{
			return false;
		}
		// The property Iris holds back for the pickup, its rep index assigned now that the class has replicated:
		// the component registers its local transform under this name.
		const FProperty* LocalTransformProperty = verse::transform_component::StaticClass()->FindPropertyByName(TEXT("__verse_0x272F15E7_LocalTransformInternal"));
		if (!TestNotNull(TEXT("Fixture setup: transform_component's replicated local transform property"), LocalTransformProperty))
		{
			return false;
		}
		LocalTransformRepIndex = LocalTransformProperty->RepIndex;
		if (!TestFalse(TEXT("Fixture setup: nothing collected the pickup while the unit stands"), ReadClientCollected() || ServerProbe->CountAccesses(EPredictedTransformTarget::Collect, /*bResimulating*/ false) > 0))
		{
			return false;
		}
		TickForSeconds(SettleSeconds);
		return true;
	}

	// A replicated child of Parent with a transform at (0, Y, 0).
	static verse::entity* CreateChild(verse::entity* Parent, double Y, EChildRelevancy Relevancy)
	{
		if (Relevancy == EChildRelevancy::Spatial)
		{
			// Whole before it joins the scene, so its replication starts with the transform in place.
			verse::entity* SpatialChild = FEntityAutomationAccess::ConstructEntity<verse::entity>(Parent);
			if (SpatialChild == nullptr)
			{
				return nullptr;
			}
			verse::transform_component* Transform = SpatialChild->CreateComponentNative<verse::transform_component>();
			SpatialChild->GetOrCreateComponentByType<verse::replication_component>();
			if (!FEntityAutomationAccess::AddEntity(Parent, SpatialChild))
			{
				return nullptr;
			}
			Transform->SetLocalFTransform(FTransform(FVector(0.0, Y, 0.0)));
			return SpatialChild;
		}
		verse::entity* Child = FEntityAutomationAccess::CreateEntity(Parent);
		if (Child == nullptr)
		{
			return nullptr;
		}
		UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Child);
		Child->CreateComponentNative<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(0.0, Y, 0.0)));
		return Child;
	}

	void FindClientObjects()
	{
		if (!Fixture.TestWorld.IsValid())
		{
			return;
		}
		if ((ClientProbe == nullptr || ClientPickupTransform == nullptr) && ServerPickup != nullptr)
		{
			if (verse::entity* ClientPickup = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerPickup, Fixture.ClientId))
			{
				const bool bProbeFound = ClientProbe != nullptr;
				ClientProbe = ClientPickup->GetComponentByType<verse::predicts_transform_probe>();
				ClientPickupTransform = ClientPickup->GetComponentByType<verse::transform_component>();
				if (ClientProbe != nullptr && !bProbeFound)
				{
					ClientProbe->OnRunEnd = [this](uint64 Frame, bool bResimulating)
					{
						if (!bResimulating)
						{
							++ClientForwardRuns;
						}
					};
				}
			}
		}
		if (ClientUnitTransform == nullptr && ServerUnit != nullptr)
		{
			if (verse::entity* ClientUnit = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerUnit, Fixture.ClientId))
			{
				ClientUnitTransform = ClientUnit->GetComponentByType<verse::transform_component>();
			}
		}
		if (ClientBystanderTransform == nullptr && ServerBystander != nullptr)
		{
			if (verse::entity* ClientBystander = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerBystander, Fixture.ClientId))
			{
				ClientBystanderTransform = ClientBystander->GetComponentByType<verse::transform_component>();
			}
		}
	}

	// Whether the client's copy of the probe says the pickup was collected.
	bool ReadClientCollected()
	{
		bool bCollected = false;
		CallOn(Fixture.ClientContext.World, [this, &bCollected]() { bCollected = ClientProbe->ReadCollected(verse::FExecutionContext::GetActiveContext()).Get(false); });
		return bCollected;
	}

	// The client pickup's global Up.
	double ClientPickupUp() const
	{
		return ClientPickupTransform->GetGlobalFTransform().GetLocation().Z;
	}

	// The client pickup's and bystander's global X.
	double ClientPickupX() const
	{
		return ClientPickupTransform->GetGlobalFTransform().GetLocation().X;
	}
	double ClientBystanderX() const
	{
		return ClientBystanderTransform->GetGlobalFTransform().GetLocation().X;
	}

	// The stamp Steps server steps before Stamp:
	// a plain frame under Fixed Tick, a step and fraction under Variable Tick.
	int32 StampStepsBack(int32 Stamp, int32 Steps) const
	{
		if (CadenceMode == UE::Cadence::Tests::ECadenceMode::FixedTick)
		{
			return Stamp - Steps;
		}
		int64 Step = 0;
		double Fraction = 0.0;
		UCadenceSubsystem::DecodeStamp(Stamp, Step, Fraction);
		return static_cast<int32>(UCadenceSubsystem::EncodeStamp(Step - Steps, Fraction));
	}

	// Signals the probe's collect event on the server from inside its next frame, once its actors ticked,
	// the way a device or input event reaches a <predicts> handler: outside any tick handler,
	// yet in the frame whose payload the pass at the frame's end sends, as every server write is.
	void SignalCollect()
	{
		SignalCollectThen([this]() { NoteServerCollectStamp(); });
	}

	/** Reads ServerCollectStamp once the server's probe has collected: called at the end of each of its tick runs and right after the collect event's signal. */
	void NoteServerCollectStamp()
	{
		const IReplicatedMovementHandler* ServerHandler = Fixture.ServerContext.World->GetReplicatedMovementHandler();
		if (!ServerCollectStamp.IsSet() && ServerHandler != nullptr && ServerProbe->CountAccesses(EPredictedTransformTarget::Collect, /*bResimulating*/ false) >= 1)
		{
			ServerCollectStamp = ServerHandler->GetCurrentReplicatedServerFrame();
		}
	}

	// SignalCollect, with Then run in the same frame once the handler ran, before the pass at the frame's end.
	void SignalCollectThen(TFunction<void()> Then)
	{
		CollectSignalHandle = FWorldDelegates::OnWorldPostActorTick.AddLambda([this, Then](UWorld* World, ELevelTick, float)
		{
			if (World != Fixture.ServerContext.World)
			{
				return;
			}
			CallOn(World, [this]()
			{
				verse::subscribable_event_intrnl* CollectEvent = CastChecked<verse::subscribable_event_intrnl>(ServerProbe->CollectEvent.Get().GetObject().Get());
				CollectEvent->Signal(FVerseValue(verse::tuple<>{}));
			});
			Then();
			// Last, through a copy: removing the delegate destroys this closure, so nothing of it is read afterwards.
			const FDelegateHandle Handle = CollectSignalHandle;
			CollectSignalHandle.Reset();
			FWorldDelegates::OnWorldPostActorTick.Remove(Handle);
		});
	}

	// One report as "[lf N sf S repeat]", "[lf N sf S older]" or "[lf N sf S X cm]".
	static FString DescribeReport(const FCadenceCorrectionReport& Report)
	{
		switch (Report.Dropped)
		{
		case ECadenceDroppedArrival::Repeat:
			return FString::Printf(TEXT(" [lf %llu sf %d repeat]"), (unsigned long long)Report.LocalFrame, Report.ServerFrame);
		case ECadenceDroppedArrival::Older:
			return FString::Printf(TEXT(" [lf %llu sf %d older]"), (unsigned long long)Report.LocalFrame, Report.ServerFrame);
		default:
			return FString::Printf(TEXT(" [lf %llu sf %d %.0f cm]"), (unsigned long long)Report.LocalFrame, Report.ServerFrame, Report.PosErrCm);
		}
	}

	// From now on the server moves the unit forward at UnitSpeedX by its clock, placed after every observed tick.
	void StartUnit()
	{
		UnitStartSeconds = ServerSeconds();
	}

	// After each observed tick: the unit where the server clock puts it,
	// so its position is a function of time, never of ticks.
	void OnObservedTick()
	{
		if (!UnitStartSeconds.IsSet())
		{
			return;
		}
		verse::transform_component* UnitTransform = ServerUnit->GetComponentByType<verse::transform_component>();
		FTransform Moved = UnitTransform->GetLocalFTransform();
		FVector Location = Moved.GetLocation();
		Location.X = UnitSpeedX * (ServerSeconds() - UnitStartSeconds.GetValue());
		Moved.SetLocation(Location);
		UnitTransform->SetLocalFTransform(Moved);
	}

	// Seconds of the unit's motion, OnTick after each tick.
	void ObserveForSeconds(double Seconds, TFunctionRef<void()> OnTick)
	{
		TickForSeconds(Seconds, [this, &OnTick]()
		{
			OnObservedTick();
			OnTick();
		});
	}

	// Ticks until Predicate holds or MaxSeconds passed, the unit moving meanwhile.
	bool ObserveUntilWithin(TFunctionRef<bool()> Predicate, double MaxSeconds)
	{
		return TickUntilWithin(Predicate, MaxSeconds, [this]() { OnObservedTick(); });
	}

	void TearDownWorlds()
	{
		if (CorrectionHandle.IsValid())
		{
			UE::Cadence::Reports::OnCorrection().Remove(CorrectionHandle);
			CorrectionHandle.Reset();
		}
		if (CollectSignalHandle.IsValid())
		{
			FWorldDelegates::OnWorldPostActorTick.Remove(CollectSignalHandle);
			CollectSignalHandle.Reset();
		}
		if (ClientProbe != nullptr)
		{
			ClientProbe->OnRunEnd = nullptr;
		}
		ServerContainer = nullptr;
		ServerPickup = nullptr;
		ServerUnit = nullptr;
		ServerBystander = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		ClientPickupTransform = nullptr;
		ClientUnitTransform = nullptr;
		ClientBystanderTransform = nullptr;
		TearDownFixture(SetupNetTests);
	}

	// The pairing the tests forbid: Collected = true on the client with the pickup where it stood before the hide.
	// Holds the hide's transform update back in Iris while Trigger collects the pickup on the server,
	// so the pairing has time to show.
	// Then asserts the payload landed the hide with the var, the pairing never showed, and Iris's copy was the repeat.
	void CollectWithTransformHeldBack(TFunctionRef<void()> Trigger)
	{
		verse::transform_component* ServerPickupTransform = ServerPickup->GetComponentByType<verse::transform_component>();

		// Held in Iris from here, as a transform update queued behind two hundred movers is:
		// the property's condition goes inactive, the half of DisableTransformReplication Iris reads,
		// while the component's own switch stays on and the <predicts> payload carries the hide.
		UE::Net::Private::FNetPropertyConditionManager::Get().SetPropertyActive(ServerPickupTransform, LocalTransformRepIndex, false);
		const double StartSeconds = ServerSeconds();
		ServerCollectStamp.Reset();
		ServerProbe->OnRunEnd = [this](uint64, bool) { NoteServerCollectStamp(); };
		Trigger();

		const bool bServerCollected = ObserveUntilWithin([this]() { return ServerProbe->CountAccesses(EPredictedTransformTarget::Collect, /*bResimulating*/ false) >= 1; }, MaxCollectSeconds);
		ServerProbe->OnRunEnd = nullptr;
		if (!TestTrue(FString::Printf(TEXT("the server collected the pickup within %.0f s of the unit setting off\n%s"), MaxCollectSeconds, *ServerProbe->Dump()), bServerCollected))
		{
			return;
		}
		const double CollectSeconds = ServerSeconds();
		const int32 VarReportsAtCollect = PickupVarCorrections.Num();
		/** The server frame the collect was written in: a var state judged for an earlier slot, a Heartbeat one run off, is not the collect's. */
		const int32 CollectStamp = ServerCollectStamp.Get(INDEX_NONE);
		/** Mapped once, now if the client can and else with the first report judged: a report keeps the local frame it was made under. */
		TOptional<uint64> CollectFrame;
		const auto MapCollectFrame = [this, CollectStamp, &CollectFrame]()
		{
			const UCadenceStateCacheSubsystem* ClientCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			uint64 Mapped = 0;
			if (!CollectFrame.IsSet() && ClientCache != nullptr && CollectStamp > 0 && ClientCache->MapServerFrameToLocal(CollectStamp, Mapped))
			{
				CollectFrame = Mapped;
			}
		};
		MapCollectFrame();
		const auto IsCollectLanding = [&MapCollectFrame, &CollectFrame](const FCadenceCorrectionReport& Report)
		{
			MapCollectFrame();
			return !Report.bOpaqueMatched && Report.LocalFrame >= CollectFrame.Get(0);
		};
		const double ServerUp = ServerPickupTransform->GetGlobalFTransform().GetLocation().Z;
		TestTrue(FString::Printf(TEXT("the server hid the pickup in the run that collected it: Up %.0f"), ServerUp), ServerUp <= VisibleAboveUp);

		// The var payload goes out the tick after the write.
		// The client's Collected follows it, its own hide or not.
		// The frame the server's collect landed in:
		// the slot of the first var state judged a mispredict in the tick the client's Collected flipped.
		// A Heartbeat the client mispredicted by a frame can land in an earlier tick,
		// so the first mispredict since the collect is not it,
		// and a second payload landing in the same tick judges Collected again before the replay catches up,
		// so the last of the tick's is not it either.
		uint64 VarLandingFrame = 0;
		int32 VarReportsSeen = PickupVarCorrections.Num();
		const bool bClientCollected = ObserveUntilWithin([this, &VarLandingFrame, &VarReportsSeen, &IsCollectLanding]()
		{
			const int32 FirstOfTick = VarReportsSeen;
			VarReportsSeen = PickupVarCorrections.Num();
			if (!ReadClientCollected())
			{
				return false;
			}
			for (int32 Index = FirstOfTick; Index < VarReportsSeen && VarLandingFrame == 0; ++Index)
			{
				if (IsCollectLanding(PickupVarCorrections[Index]))
				{
					VarLandingFrame = PickupVarCorrections[Index].LocalFrame;
				}
			}
			return true;
		}, MaxVarSeconds);
		const int32 ClientHidesAtLanding = ClientProbe->CountAccesses(EPredictedTransformTarget::Collect, /*bResimulating*/ false);
		const int32 ClientResimulatedHidesAtLanding = ClientProbe->CountAccesses(EPredictedTransformTarget::Collect, /*bResimulating*/ true);
		const double UpAtLanding = ClientPickupUp();
		if (!TestTrue(FString::Printf(TEXT("the client's Collected followed within %.0f s of the server's collect\n%s"), MaxVarSeconds, *ClientProbe->Dump()), bClientCollected))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("the pickup is hidden at the landing observation: Up %.0f"), UpAtLanding), UpAtLanding <= VisibleAboveUp);
		const double LandingSeconds = ServerSeconds();

		// The window under test: the client knows the pickup is collected and its transform update has not arrived.
		int32 HeldTicks = 0;
		int32 VisibleTicks = 0;
		FString VisibleSummary;
		ObserveForSeconds(HoldSeconds, [this, &HeldTicks, &VisibleTicks, &VisibleSummary, CollectSeconds]()
		{
			++HeldTicks;
			const double Up = ClientPickupUp();
			if (ReadClientCollected() && Up > VisibleAboveUp)
			{
				++VisibleTicks;
				if (VisibleTicks <= 4)
				{
					VisibleSummary += FString::Printf(TEXT(" [%.2f s after the collect: Up %.0f]"), ServerSeconds() - CollectSeconds, Up);
				}
			}
		});

		// The hide turned the pickup too: what the payload landed for its rotation, read before Iris resumes.
		const double ClientYawAfterHold = ClientPickupTransform->GetGlobalFTransform().GetRotation().Rotator().Yaw;
		const double ServerYaw = ServerPickupTransform->GetGlobalFTransform().GetRotation().Rotator().Yaw;

		// A client that collected on its own before the server's state arrived flipped nothing when it landed:
		// then the first var state judged a mispredict since the collect, Collected false here against true there.
		for (int32 Index = VarReportsAtCollect; Index < PickupVarCorrections.Num() && VarLandingFrame == 0; ++Index)
		{
			if (IsCollectLanding(PickupVarCorrections[Index]))
			{
				VarLandingFrame = PickupVarCorrections[Index].LocalFrame;
			}
		}
		// The slot of that frame holds the hide: the payload landed the transform there,
		// whether the cache judged it against a prediction or, for a pickup the client never wrote,
		// kept it as the server's state for a replay to play back.
		FCadenceSourceState LandedState;
		const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		const bool bTransformLandedWithVar = VarLandingFrame != 0 && StateCache != nullptr && StateCache->ReadCapturedState(ClientPickupTransform, VarLandingFrame, LandedState) && LandedState.Summary.X.Z <= VisibleAboveUp;

		// Iris sends the held property now: the hide under the stamp of the write, the one the payload already carried.
		UE::Net::Private::FNetPropertyConditionManager::Get().SetPropertyActive(ServerPickupTransform, LocalTransformRepIndex, true);
		const double ResumeSeconds = ServerSeconds();
		const int32 TransformCorrectionsAtResume = PickupTransformCorrections.Num();
		// Iris's delivery of the held transform:
		// the state cache reports it, as the repeat it drops or as the correction it judges.
		const bool bIrisDelivered = ObserveUntilWithin([this, TransformCorrectionsAtResume]() { return PickupTransformCorrections.Num() > TransformCorrectionsAtResume; }, MaxResumeSeconds);
		const double DeliverySeconds = ServerSeconds();
		const bool bHiddenAfterResume = ClientPickupUp() <= VisibleAboveUp;

		FString Corrections;
		for (const FCadenceCorrectionReport& Report : PickupVarCorrections)
		{
			if (Corrections.Len() < 400)
			{
				Corrections += FString::Printf(TEXT(" [lf %llu sf %d %s]"), (unsigned long long)Report.LocalFrame, Report.ServerFrame, Report.bOpaqueMatched ? TEXT("matched") : TEXT("mispredicted"));
			}
		}
		FString TransformCorrections;
		for (const FCadenceCorrectionReport& Report : PickupTransformCorrections)
		{
			if (TransformCorrections.Len() < 300)
			{
				TransformCorrections += DescribeReport(Report);
			}
		}
		AddInfo(FString::Printf(TEXT("the server collected %.2f s after the trigger, its pickup at Up %.0f; the client's Collected followed %.2f s later with its pickup at Up %.0f, having hidden it itself in %d forward and %d replayed runs by then; the var landed at lf %llu and the transform %s with it; %d of %d held-back ticks showed the pickup%s; Iris delivered the held transform %.2f s after its replication resumed: %s, the pickup hidden then: %s, %d transform reports after the resume; the pickup's var states the client judged:%s; its transforms:%s"),
			CollectSeconds - StartSeconds, ServerUp, LandingSeconds - CollectSeconds, UpAtLanding, ClientHidesAtLanding, ClientResimulatedHidesAtLanding, (unsigned long long)VarLandingFrame, bTransformLandedWithVar ? TEXT("landed") : TEXT("did not land"), VisibleTicks, HeldTicks, *VisibleSummary,
			DeliverySeconds - ResumeSeconds, bIrisDelivered ? TEXT("yes") : TEXT("no"), bHiddenAfterResume ? TEXT("yes") : TEXT("no"), PickupTransformCorrections.Num() - TransformCorrectionsAtResume, *Corrections, *TransformCorrections));
		// The payload carries the hide with the var (SceneGraph.Predicts.ReplicateTransformAlongPayload),
		// so the two land in one slot and the restore is the server's state.
		TestTrue(FString::Printf(TEXT("the pickup's transform landed in the var's slot, local frame %llu%s, the collect written in server frame %d:%s"), (unsigned long long)VarLandingFrame, VarLandingFrame == 0 ? TEXT(" (no var mispredict since the collect)") : TEXT(""), CollectStamp, *TransformCorrections), bTransformLandedWithVar);
		// The rotation rode along whole: the payload carries it as the native struct it is.
		TestTrue(FString::Printf(TEXT("the pickup's rotation landed with the var: client yaw %.1f, server yaw %.1f"), ClientYawAfterHold, ServerYaw), FMath::Abs(FMath::FindDeltaAngleDegrees(ClientYawAfterHold, ServerYaw)) < 0.5);
		TestEqual(FString::Printf(TEXT("no client tick pairs Collected = true with the pickup above Up %.0f while its transform update is held back: %d of %d did%s\n%s"),
			VisibleAboveUp, VisibleTicks, HeldTicks, *VisibleSummary, *ClientProbe->Dump()), VisibleTicks, 0);
		// Iris then delivers the same hide under the same stamp,
		// the write made in the last step before the replication pass, the default here:
		// the state cache drops a landing its slot already holds under the same stamp
		// with a state the compare cannot tell apart, before judging it, and reports the repeat.
		if (TestTrue(FString::Printf(TEXT("Iris delivers the held transform within %.0f s of its replication resuming"), MaxResumeSeconds), bIrisDelivered))
		{
			const FCadenceCorrectionReport& Delivery = PickupTransformCorrections[TransformCorrectionsAtResume];
			TestTrue(FString::Printf(TEXT("the delivery is the repeat of the hide the payload landed at local frame %llu:%s"), (unsigned long long)VarLandingFrame, *TransformCorrections), Delivery.Dropped == ECadenceDroppedArrival::Repeat && Delivery.LocalFrame == VarLandingFrame);
		}
		int32 CorrectionsAfterResume = 0;
		for (int32 Index = TransformCorrectionsAtResume; Index < PickupTransformCorrections.Num(); ++Index)
		{
			CorrectionsAfterResume += PickupTransformCorrections[Index].Dropped == ECadenceDroppedArrival::None ? 1 : 0;
		}
		TestEqual(FString::Printf(TEXT("no transform correction follows the resumed replication, the Iris copy of the hide being no newer than the payload's:%s"), *TransformCorrections), CorrectionsAfterResume, 0);
		TestTrue(FString::Printf(TEXT("the pickup is hidden once its transform replication resumed: Up %.0f"), ClientPickupUp()), bHiddenAfterResume);
		// Every client the pickup is relevant to was sent the hide, so its transform left the roots of the reachability walk.
		TestFalse(TEXT("the pickup's transform is no native field root once the client was sent the hide"), VersePredicts().DebugIsNativeFieldRoot(ServerPickupTransform));
	}

END_DEFINE_CADENCE_SPEC(FCollectedPickupTests)

void FCollectedPickupTests::Define()
{
	AfterEach([this]()
	{
		TearDownWorlds();
	});

	DefineForEachCadenceMode([this]()
	{
		// The collect of the island: the server-driven unit comes forward
		// and the pickup's own <predicts> tick handler collects it.
		It("collected pickup stays hidden when its var lands first", [this]()
		{
			if (!SetUpWorlds())
			{
				return;
			}
			CollectWithTransformHeldBack([this]() { StartUnit(); });
		});

		// The same collect through a <predicts> handler subscribed to a Verse event,
		// signaled on the server from outside any tick handler, as a device or input event is:
		// the event dispatch brackets the server's run of the handler like the tick listenable does,
		// so the hide rides the payload too.
		It("collected through an event handler stays hidden when its var lands first", [this]()
		{
			if (!SetUpWorlds())
			{
				return;
			}
			CollectWithTransformHeldBack([this]() { SignalCollect(); });
		});

		// The hide makes the pickup's transform a root of the <predicts> reachability walk,
		// and it stays one for as long as a client is owed that hide.
		// Here the pickup is out of the client's range when the handler hides it,
		// so the root lasts through the passes until the pickup is back and the client was sent the hide.
		It("a root lasts while owed", [this]()
		{
			if (!SetUpWorlds(EChildRelevancy::Spatial))
			{
				return;
			}
			verse::transform_component* ServerPickupTransform = ServerPickup->GetComponentByType<verse::transform_component>();
			TestFalse(TEXT("no handler wrote the pickup's transform yet, so it is no root"), VersePredicts().DebugIsNativeFieldRoot(ServerPickupTransform));

			// Out of range: an ordinary server write, and the client drops its copy of the pickup, probe and transform with it.
			ClientProbe->OnRunEnd = nullptr;
			ClientProbe = nullptr;
			ClientPickupTransform = nullptr;
			ServerPickupTransform->SetLocalFTransform(FTransform(FVector(OutOfRangeX, 0.0, 0.0)));
			const bool bClientDropped = TickUntilWithin([this]() { return !Fixture.TestWorld->DoesReplicatedObjectExistOnClient(ServerPickup, Fixture.ClientId); }, MaxRelevancySeconds);
			if (!TestTrue(FString::Printf(TEXT("the client dropped the pickup within %.0f s of the server moving it to X %.0f"), MaxRelevancySeconds, OutOfRangeX), bClientDropped))
			{
				return;
			}
			TestFalse(TEXT("a write outside any handler makes no root"), VersePredicts().DebugIsNativeFieldRoot(ServerPickupTransform));

			// The hide, written by the event's handler while the client cannot be sent it.
			SignalCollectThen([this, ServerPickupTransform]() { RootInHideFrame = VersePredicts().DebugIsNativeFieldRoot(ServerPickupTransform); });
			const bool bServerCollected = TickUntilWithin([this]() { return ServerProbe->CountAccesses(EPredictedTransformTarget::Collect, /*bResimulating*/ false) >= 1; }, MaxCollectSeconds);
			if (!TestTrue(FString::Printf(TEXT("the server collected the pickup within %.0f s of the event\n%s"), MaxCollectSeconds, *ServerProbe->Dump()), bServerCollected))
			{
				return;
			}
			TestTrue(TEXT("the hide made the pickup's transform a root, read in the frame of the write before its pass"), RootInHideFrame.Get(false));

			// Passes run meanwhile, the probe's Heartbeat marking one every tick, and none can send the hide.
			TickForSeconds(OwedSeconds);
			TestTrue(TEXT("the root lasts while the client, out of range, is owed the hide"), VersePredicts().DebugIsNativeFieldRoot(ServerPickupTransform));
			TestFalse(TEXT("the client still has no pickup"), Fixture.TestWorld->DoesReplicatedObjectExistOnClient(ServerPickup, Fixture.ClientId));

			// Back in range, hidden as the handler left it: the client gets a pickup again and is sent the hide it was owed.
			FTransform Back = ServerPickupTransform->GetLocalFTransform();
			FVector BackLocation = Back.GetLocation();
			BackLocation.X = 0.0;
			Back.SetLocation(BackLocation);
			ServerPickupTransform->SetLocalFTransform(Back);
			const bool bClientBack = TickUntilWithin([this]()
			{
				FindClientObjects();
				return ClientProbe != nullptr && ClientPickupTransform != nullptr;
			}, MaxRelevancySeconds);
			if (!TestTrue(FString::Printf(TEXT("the client has the pickup again within %.0f s of the server moving it back"), MaxRelevancySeconds), bClientBack))
			{
				return;
			}
			const bool bRootGone = TickUntilWithin([ServerPickupTransform]() { return !VersePredicts().DebugIsNativeFieldRoot(ServerPickupTransform); }, MaxLandingSeconds);
			TestTrue(FString::Printf(TEXT("the root is gone within %.0f s of the client having the pickup again, the hide it was owed sent"), MaxLandingSeconds), bRootGone);
			const bool bClientCollected = TickUntilWithin([this]() { return ReadClientCollected(); }, MaxVarSeconds);
			TestTrue(FString::Printf(TEXT("the client's new probe says the pickup was collected within %.0f s"), MaxVarSeconds), bClientCollected);
			TestTrue(FString::Printf(TEXT("the client's new pickup is hidden: Up %.0f"), ClientPickupUp()), ClientPickupUp() <= VisibleAboveUp);
		});

		// A payload copy applied behind an Iris update of a later write:
		// a payload stalls on an object the client has not received yet
		// while the server writes the transform again outside any <predicts> handler.
		// The bystander is tracked by nothing, so no slot judges it:
		// the state cache's record of the newest server frame the object holds does,
		// and the late copy changes nothing.
		It("a late payload copy older than Iris's newest changes nothing", [this]()
		{
			if (!SetUpWorlds())
			{
				return;
			}
			const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			TestFalse(TEXT("nothing tracks the bystander on the client"), StateCache != nullptr && StateCache->IsTracked(ClientBystanderTransform));

			// The server moves the bystander:
			// an ordinary write, Iris its only channel, under the stamp of the server's frame.
			verse::transform_component* ServerBystanderTransform = ServerBystander->GetComponentByType<verse::transform_component>();
			ServerBystanderTransform->SetLocalFTransform(FTransform(FVector(MoveX, BystanderY, 0.0)));
			const IReplicatedMovementHandler* ServerHandler = Fixture.ServerContext.World->GetReplicatedMovementHandler();
			const int32 MoveStamp = ServerHandler != nullptr ? ServerHandler->GetCurrentReplicatedServerFrame() : INDEX_NONE;
			const bool bClientMoved = TickUntilWithin([this]() { return FMath::IsNearlyEqual(ClientBystanderX(), MoveX, 1.0); }, MaxLandingSeconds);
			if (!TestTrue(FString::Printf(TEXT("Iris moved the client's bystander to X %.0f within %.0f s (X %.1f)"), MoveX, MaxLandingSeconds, ClientBystanderX()), bClientMoved)
				|| !TestTrue(FString::Printf(TEXT("the move carried a server frame stamp (%d)"), MoveStamp), MoveStamp > 1))
			{
				return;
			}

			// The payload copy of an older write, the bystander where it stood before the move,
			// delivered after Iris's newer one.
			const int32 ReportsBeforeCopy = BystanderTransformCorrections.Num();
			ClientBystanderTransform->ReceiveReplicatedLocalTransform(MoveStamp - 1, VerseSpatialMath::CreateFromFTransform(FTransform(FVector(0.0, BystanderY, 0.0))));
			TickForSeconds(SettleAfterLandingSeconds);

			FString Reports;
			bool bDroppedAsOlder = false;
			for (int32 Index = ReportsBeforeCopy; Index < BystanderTransformCorrections.Num(); ++Index)
			{
				const FCadenceCorrectionReport& Report = BystanderTransformCorrections[Index];
				Reports += DescribeReport(Report);
				bDroppedAsOlder |= Report.Dropped == ECadenceDroppedArrival::Older && Report.ServerFrame == MoveStamp - 1;
			}
			TestTrue(FString::Printf(TEXT("the bystander keeps Iris's newer position: X %.1f against the move's %.0f"), ClientBystanderX(), MoveX), FMath::IsNearlyEqual(ClientBystanderX(), MoveX, 1.0));
			TestTrue(FString::Printf(TEXT("the late copy, stamped %d behind the move's %d, was dropped as older than the newest frame the bystander received:%s"), MoveStamp - 1, MoveStamp, *Reports), bDroppedAsOlder);
		});

		// A payload copy of a frame Iris already delivered is behind it, whatever state it carries:
		// Iris reads the frame's last state and sends again when that changes,
		// so its copy is the one the pickup ends on.
		// Two Iris updates under one stamp are another matter,
		// the second a newer state the slot takes: SharedSlot pins that.
		It("a payload copy behind Iris under one stamp", [this]()
		{
			if (!SetUpWorlds())
			{
				return;
			}
			// The server moves the pickup: Iris carries it under the stamp of the write's frame,
			// and the client's cache lands it in that frame's slot,
			// the server's state for a pickup the client never wrote, which the stock path then shows.
			verse::transform_component* ServerPickupTransform = ServerPickup->GetComponentByType<verse::transform_component>();
			ServerPickupTransform->SetLocalFTransform(FTransform(FVector(MoveX, 0.0, 0.0)));
			const IReplicatedMovementHandler* ServerHandler = Fixture.ServerContext.World->GetReplicatedMovementHandler();
			const int32 MoveStamp = ServerHandler != nullptr ? ServerHandler->GetCurrentReplicatedServerFrame() : INDEX_NONE;
			const bool bClientMoved = TickUntilWithin([this]() { return FMath::IsNearlyEqual(ClientPickupX(), MoveX, 1.0); }, MaxLandingSeconds);
			if (!TestTrue(FString::Printf(TEXT("Iris moved the client's pickup to X %.0f within %.0f s (X %.1f)"), MoveX, MaxLandingSeconds, ClientPickupX()), bClientMoved)
				|| !TestTrue(FString::Printf(TEXT("the move carried a server frame stamp (%d)"), MoveStamp), MoveStamp > 1))
			{
				return;
			}

			// The payload's copy of that frame arrives after Iris's, with another position.
			const int32 ReportsBeforeCopy = PickupTransformCorrections.Num();
			ClientPickupTransform->ReceiveReplicatedLocalTransform(MoveStamp, VerseSpatialMath::CreateFromFTransform(FTransform(FVector(SecondMoveX, 0.0, 0.0))));
			TickForSeconds(SettleAfterLandingSeconds);

			FString Reports;
			bool bDroppedAsOlder = false;
			for (int32 Index = ReportsBeforeCopy; Index < PickupTransformCorrections.Num(); ++Index)
			{
				const FCadenceCorrectionReport& Report = PickupTransformCorrections[Index];
				Reports += DescribeReport(Report);
				bDroppedAsOlder |= Report.Dropped == ECadenceDroppedArrival::Older && Report.ServerFrame == MoveStamp;
			}
			TestTrue(FString::Printf(TEXT("the payload copy under stamp %d was dropped behind Iris's:%s"), MoveStamp, *Reports), bDroppedAsOlder);
			TestTrue(FString::Printf(TEXT("the pickup keeps Iris's state: X %.1f against %.0f"), ClientPickupX(), MoveX), FMath::IsNearlyEqual(ClientPickupX(), MoveX, 1.0));
			UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			uint64 MoveFrame = 0;
			FCadenceSourceState Slot;
			const bool bSlotRead = StateCache != nullptr && StateCache->MapServerFrameToLocal(MoveStamp, MoveFrame) && StateCache->ReadCapturedState(ClientPickupTransform, MoveFrame, Slot);
			TestTrue(FString::Printf(TEXT("the move's slot keeps Iris's state: X %.1f against %.0f"), bSlotRead ? Slot.Summary.X.X : -1.0, MoveX), bSlotRead && FMath::IsNearlyEqual(Slot.Summary.X.X, MoveX, 1.0));
		});

		// A copy of a write before the move, arriving after it on a source nothing predicts:
		// it maps to an earlier slot the ring still holds, where it is history alone, so the head keeps the move.
		It("a late payload copy older than the move on the pickup is history alone", [this]()
		{
			if (!SetUpWorlds())
			{
				return;
			}
			verse::transform_component* ServerPickupTransform = ServerPickup->GetComponentByType<verse::transform_component>();
			ServerPickupTransform->SetLocalFTransform(FTransform(FVector(MoveX, 0.0, 0.0)));
			const IReplicatedMovementHandler* ServerHandler = Fixture.ServerContext.World->GetReplicatedMovementHandler();
			const int32 MoveStamp = ServerHandler != nullptr ? ServerHandler->GetCurrentReplicatedServerFrame() : INDEX_NONE;
			const bool bClientMoved = TickUntilWithin([this]() { return FMath::IsNearlyEqual(ClientPickupX(), MoveX, 1.0); }, MaxLandingSeconds);
			if (!TestTrue(FString::Printf(TEXT("Iris moved the client's pickup to X %.0f within %.0f s (X %.1f)"), MoveX, MaxLandingSeconds, ClientPickupX()), bClientMoved)
				|| !TestTrue(FString::Printf(TEXT("the move carried a server frame stamp (%d)"), MoveStamp), MoveStamp > 1))
			{
				return;
			}
			TickForSeconds(SettleAfterLandingSeconds);

			const int32 OlderStamp = StampStepsBack(MoveStamp, 1);
			UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("the client has a Cadence state cache"), StateCache);
			uint64 OlderFrame = 0;
			uint64 MoveFrame = 0;
			// History only in a slot of its own: in the move's slot the copy would be another write of that instant.
			if (!TestTrue(FString::Printf(TEXT("the older stamp %d maps to a client frame before the one the move's stamp %d maps to"), OlderStamp, MoveStamp),
				StateCache->MapServerFrameToLocal(OlderStamp, OlderFrame) && StateCache->MapServerFrameToLocal(MoveStamp, MoveFrame) && OlderFrame < MoveFrame))
			{
				return;
			}
			ClientPickupTransform->ReceiveReplicatedLocalTransform(OlderStamp, VerseSpatialMath::CreateFromFTransform(FTransform(FVector(HistoryX, 0.0, 0.0))));
			TickForSeconds(SettleAfterLandingSeconds);
			TestTrue(FString::Printf(TEXT("the pickup keeps the move: X %.1f against %.0f"), ClientPickupX(), MoveX), FMath::IsNearlyEqual(ClientPickupX(), MoveX, 1.0));
			FCadenceSourceState Older;
			const bool bOlderRead = StateCache->ReadCapturedState(ClientPickupTransform, OlderFrame, Older);
			TestTrue(FString::Printf(TEXT("the older copy landed in its own slot as history: X %.1f against %.0f"), bOlderRead ? Older.Summary.X.X : -1.0, HistoryX),
				bOlderRead && FMath::IsNearlyEqual(Older.Summary.X.X, HistoryX, 1.0));
		});

		// The event's handler hides the pickup and marks the transform for the frame's payload.
		// A disable in the same frame, after the run, cancels the mark,
		// so with Iris's property off as well the hide reaches no client:
		// the client's Collected flips, its pickup stays.
		It("a hide whose replication is disabled in the same frame reaches no client", [this]()
		{
			if (!SetUpWorlds())
			{
				return;
			}
			verse::transform_component* ServerPickupTransform = ServerPickup->GetComponentByType<verse::transform_component>();
			SignalCollectThen([ServerPickupTransform]() { ServerPickupTransform->DisableTransformReplication(); });
			const bool bServerCollected = ObserveUntilWithin([this]() { return ServerProbe->CountAccesses(EPredictedTransformTarget::Collect, /*bResimulating*/ false) >= 1; }, MaxCollectSeconds);
			if (!TestTrue(FString::Printf(TEXT("the server collected the pickup within %.0f s"), MaxCollectSeconds), bServerCollected))
			{
				return;
			}
			const bool bClientCollected = ObserveUntilWithin([this]() { return ReadClientCollected(); }, MaxVarSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client's Collected followed within %.0f s"), MaxVarSeconds), bClientCollected))
			{
				return;
			}
			ObserveForSeconds(HoldSeconds, []() {});
			TestTrue(FString::Printf(TEXT("the pickup stays where it was on the client, Up %.0f: no channel carried the hide"), ClientPickupUp()), ClientPickupUp() > VisibleAboveUp);
		});
	});
}

} // namespace CadenceSceneGraphTests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
