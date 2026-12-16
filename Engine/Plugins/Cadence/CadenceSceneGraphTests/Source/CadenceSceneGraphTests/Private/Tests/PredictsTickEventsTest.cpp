// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PredictsTickEventsProbe.h"

#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceTestWorlds.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "EntityVerseEngineSubsystem.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "IVersePredictsModule.h"
#include "Misc/AutomationTest.h"
#include "ReplicationEntityComponent.h"
#include "SimulationEntity.h"
#include "Tests/NetTestHelpers.h"
#include "TickEvents.h"
#include "TransformEntityComponent.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseExecution.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace CadenceSceneGraphTests
{

// A <predicts> handler subscribed to component.TickEvents runs on clients under Cadence from the regular phase signal,
// and Cadence re-fires it on the frames it resimulates: exactly the frames it ticked forward,
// nothing before it started or after it stopped.
// Server and client worlds come from the Cadence fixture, under each Cadence tick model or without Cadence.
BEGIN_DEFINE_CADENCE_SPEC(FPredictsTickEventsTest, UE::Cadence::Tests::FWorldsSpecBase, "Cadence.SceneGraph.TickEvents", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;

	verse::entity* ServerProbeEntity = nullptr;
	verse::predicts_tick_events_probe* ServerProbe = nullptr;
	verse::predicts_tick_events_probe* ClientProbe = nullptr;

	// What the owned pure object spec reads back from a client forward frame, written by the hook the probe holds.
	bool bClientNode = false;
	bool bContextValid = false;
	int32 ClientDelivered = -1;
	int32 ClientResolved = 0;
	int32 ClientOwned = 0;

	static constexpr int32 MaxSetupTicks = 300;
	// Frames each side holds its packets back under Cadence, so a correction rewinds several frames.
	static constexpr uint32 LagFrames = 4;

	// Server and one client, the probe on a replicated entity of the server's simulation entity,
	// and the client running the probe's <predicts> tick handler.
	// Under a Cadence mode, Cadence is engaged on both sides first.
	virtual bool SetUpWorlds() override
	{
		const bool bCadence = (CadenceMode != UE::Cadence::Tests::ECadenceMode::Off);
		Fixture.LagFrames = LagFrames;
		ServerProbeEntity = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;

		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		if (!TestNotNull(TEXT("Verse.Predicts.Enabled cvar exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"))))
		{
			return false;
		}
		// Through the fixture's scoped cvars: at teardown they unset the priority they raised,
		// so a later spec can still scope the cvar at a lower priority.
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);

		UE::Cadence::Tests::FFixtureOptions Options = FixtureOptions();
		Options.bSwapPlayerInput = bCadence;
		Options.OnWorldsCreated = [this](UE::Net::FTestWorlds& TestWorld) { SetupNetTests.OnTestWorldCreated(TestWorld); };
		if (!Fixture.SetUp(*this, Options))
		{
			return false;
		}

		{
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
			// Replicated, so the client owns the probe object a replicated <predicts> handler's Self resolves to.
			UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerProbeEntity);
			ServerProbe = ServerProbeEntity->CreateComponentNative<verse::predicts_tick_events_probe>();
			if (!TestNotNull(TEXT("Fixture setup: predicts_tick_events_probe"), ServerProbe))
			{
				return false;
			}
		}

		if (bCadence)
		{
			const bool bEngaged = Fixture.TickUntilEngaged(MaxSetupTicks);
			if (!TestTrue(FString::Printf(TEXT("Fixture setup: Cadence engaged on the server and the client within %d ticks"), MaxSetupTicks), bEngaged))
			{
				return false;
			}
		}

		// The entity must replicate and, under Cadence, Predicts must deliver the handler (batched every 0.1 s) before the client ticks it.
		const bool bClientReady = Fixture.TickUntil([this, bCadence]()
		{
			return FindClientProbe() != nullptr && (!bCadence || ClientProbe->CountRuns(EPredictsTickKind::Predicts, /*bResimulating*/ false) > 0);
		}, MaxSetupTicks);
		return TestTrue(FString::Printf(TEXT("Fixture setup: the client has the probe and, under Cadence, ran the <predicts> TickEvents handler within %d ticks. If it did not, the subscription never reached Predicts or the client could not resolve its event.\n%s"),
			MaxSetupTicks, ClientProbe ? *ClientProbe->Dump() : TEXT("<no client probe>")), bClientReady);
	}

	verse::predicts_tick_events_probe* FindClientProbe()
	{
		if (ClientProbe == nullptr && Fixture.TestWorld.IsValid() && ServerProbeEntity != nullptr)
		{
			if (verse::entity* ClientEntity = Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerProbeEntity, Fixture.ClientId)))
			{
				ClientProbe = ClientEntity->GetComponentByType<verse::predicts_tick_events_probe>();
			}
		}
		return ClientProbe;
	}

	// Calls the probe's native-callable Cancel on the server, under its GWorld and the simulation entity's content scope.
	void CancelPredictsOnServer()
	{
		UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
		verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
		UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), ServerSim);
		ServerProbe->CancelPredicts(verse::FExecutionContext::GetActiveContext());
	}

	// Runs Call under World's GWorld and simulation entity scope, the way a spec reaches a probe's native-callable.
	void CallOn(UWorld* World, TFunctionRef<void()> Call)
	{
		UE::Cadence::Tests::FScopedGWorld ScopedGWorld(World);
		verse::simulation_entity* Sim = ASimulationEntity::GetSimulationEntity(World, World->PersistentLevel);
		UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), Sim);
		Call();
	}

	void TearDownWorlds()
	{
		if (ClientProbe != nullptr)
		{
			ClientProbe->OnForwardPostRun = nullptr;
		}
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		ServerProbeEntity = nullptr;
		Fixture.TearDown();
		// Predicts keeps per-client state with no per-world cleanup, so drop it or the destroyed test worlds leak.
		VersePredicts().ResetAllDataAndCallbacks();
		SetupNetTests.AfterEach();
	}

END_DEFINE_CADENCE_SPEC(FPredictsTickEventsTest)

void FPredictsTickEventsTest::Define()
{
	AfterEach([this]()
	{
		TearDownWorlds();
	});

	DefineForCadenceMode(UE::Cadence::Tests::ECadenceMode::Off, [this]()
	{
		It("client runs nothing without Cadence", [this]()
		{
			Fixture.Tick(30);

			TestEqual(FString::Printf(TEXT("no forward client run without Cadence\n%s"), *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Predicts, false), 0);
			TestEqual(TEXT("no resimulated client run without Cadence"), ClientProbe->CountRuns(EPredictsTickKind::Predicts, true), 0);
			TestEqual(FString::Printf(TEXT("the <dictates> handler never runs on the client\n%s"), *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Dictates, false) + ClientProbe->CountRuns(EPredictsTickKind::Dictates, true), 0);
			TestTrue(TEXT("the server runs the <predicts> handler"), ServerProbe->CountRuns(EPredictsTickKind::Predicts, false) > 0);
			TestTrue(TEXT("the server runs the <dictates> handler"), ServerProbe->CountRuns(EPredictsTickKind::Dictates, false) > 0);
		});
	});

	DefineForEachCadenceMode([this]()
	{
		It("cvar stops and resumes predicted ticking", [this]()
		{
			IConsoleVariable* PredictsTick = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.PredictsTick"));
			ENTITY_TEST_NOT_NULL(TEXT("cadence.PredictsTick exists"), PredictsTick);

			// Off: nothing runs forward or replayed from the next frame on.
			Fixture.CVars.SetInt(TEXT("cadence.PredictsTick"), 0);
			if (!TestEqual(TEXT("cadence.PredictsTick reads 0"), PredictsTick->GetInt(), 0))
			{
				return;
			}
			const int32 ForwardOff = ClientProbe->CountRuns(EPredictsTickKind::Predicts, false);
			const int32 ResimOff = ClientProbe->CountRuns(EPredictsTickKind::Predicts, true);
			Fixture.Tick(60);
			TestEqual(FString::Printf(TEXT("no forward client run while the cvar is off\n%s"), *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Predicts, false), ForwardOff);
			TestEqual(FString::Printf(TEXT("no resimulated client run while the cvar is off\n%s"), *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Predicts, true), ResimOff);

			// Back on: the forward runs resume within a few frames.
			Fixture.CVars.SetInt(TEXT("cadence.PredictsTick"), 1);
			if (!TestEqual(TEXT("cadence.PredictsTick reads 1"), PredictsTick->GetInt(), 1))
			{
				return;
			}
			const bool bResumed = Fixture.TickUntil([this, ForwardOff]() { return ClientProbe->CountRuns(EPredictsTickKind::Predicts, false) > ForwardOff; }, 60);
			TestTrue(FString::Printf(TEXT("forward client runs resume once the cvar is back on\n%s"), *ClientProbe->Dump()), bResumed);
		});

		It("replay re-fires the forward frames", [this]()
		{
			const int32 ForwardBefore = ClientProbe->CountRuns(EPredictsTickKind::Predicts, false);
			const int32 ResimBefore = ClientProbe->CountRuns(EPredictsTickKind::Predicts, true);
			const uint64 FrameBefore = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
			Fixture.Tick(120);
			// A Cadence frame is a sub-tick under Fixed Tick, so 120 engine frames are about 60 of them.
			const int32 FramesAdvanced = static_cast<int32>(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) - FrameBefore);

			TestTrue(TEXT("the client advanced Cadence frames over 120 engine frames"), FramesAdvanced > 0);
			TestEqual(FString::Printf(TEXT("one forward client run per Cadence frame over 120 engine frames (%d Cadence frames)\n%s"), FramesAdvanced, *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Predicts, false) - ForwardBefore, FramesAdvanced);
			TestTrue(FString::Printf(TEXT("the client re-fired the handler on at least one resimulated frame in 120 frames\n%s"), *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Predicts, true) - ResimBefore > 0);
			TestTrue(FString::Printf(TEXT("every resimulated run is at a frame the handler ran forward\n%s"), *ClientProbe->Dump()), ClientProbe->ResimulatedRunsAreForwardFrames(EPredictsTickKind::Predicts));
			TestEqual(TEXT("the server never resimulates"), ServerProbe->CountRuns(EPredictsTickKind::Predicts, true), 0);
			TestEqual(FString::Printf(TEXT("the <dictates> handler never runs on the client\n%s"), *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Dictates, false) + ClientProbe->CountRuns(EPredictsTickKind::Dictates, true), 0);
		});

		It("server cancel stops client and replay", [this]()
		{
			Fixture.Tick(30);
			CancelPredictsOnServer();

			// The client learns the stop when Predicts replicates it: its forward runs stop growing. Sampled once per Cadence frame: under Fixed Tick
			// an engine frame may run no sub-tick, which would read as a stop.
			int32 ForwardRuns = ClientProbe->CountRuns(EPredictsTickKind::Predicts, false);
			uint64 SampledFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
			const bool bStopped = Fixture.TickUntil([this, &ForwardRuns, &SampledFrame]()
			{
				const uint64 Frame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
				if (Frame == SampledFrame)
				{
					return false;
				}
				SampledFrame = Frame;
				const int32 Now = ClientProbe->CountRuns(EPredictsTickKind::Predicts, false);
				const bool bSame = (Now == ForwardRuns);
				ForwardRuns = Now;
				return bSame;
			}, 120);
			if (!TestTrue(FString::Printf(TEXT("the client stopped running the cancelled handler within 120 frames\n%s"), *ClientProbe->Dump()), bStopped))
			{
				return;
			}
			const int32 HeartbeatResimAtStop = ClientProbe->CountRuns(EPredictsTickKind::Heartbeat, true);
			const int32 ResimRunsAtStop = ClientProbe->CountRuns(EPredictsTickKind::Predicts, true);

			// The heartbeat keeps the corrections coming after the stop under Variable Tick; the server nudges do under Fixed Tick.
			Fixture.Tick(60);

			TestTrue(FString::Printf(TEXT("the client still resimulates after the stop (the heartbeat re-fires)\n%s"), *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Heartbeat, true) > HeartbeatResimAtStop);
			TestTrue(FString::Printf(TEXT("the cancelled handler was re-fired on replayed frames before its stop\n%s"), *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Predicts, true) > 0);
			TestTrue(FString::Printf(TEXT("every resimulated run of the cancelled handler is at a frame it ran forward, none past its stop\n%s"), *ClientProbe->Dump()), ClientProbe->ResimulatedRunsAreForwardFrames(EPredictsTickKind::Predicts));
			TestEqual(FString::Printf(TEXT("the cancelled handler ran no further forward frame\n%s"), *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Predicts, false), ForwardRuns);
			TestEqual(FString::Printf(TEXT("no replayed run of the cancelled handler once its stop reached the client\n%s"), *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Predicts, true), ResimRunsAtStop);
		});

		It("replayed phases keep engine order", [this]()
		{
			Fixture.Tick(120);

			int32 FramesChecked = 0;
			const bool bOrdered = ClientProbe->ResimulatedRunsPrecede(EPredictsTickKind::Predicts, EPredictsTickKind::Post, FramesChecked);
			TestTrue(FString::Printf(TEXT("the client ran the PostPhysics handler forward\n%s"), *ClientProbe->Dump()), ClientProbe->CountRuns(EPredictsTickKind::Post, false) > 0);
			TestTrue(FString::Printf(TEXT("at least one replayed frame re-fired both the PrePhysics and the PostPhysics handler\n%s"), *ClientProbe->Dump()), FramesChecked > 0);
			TestTrue(FString::Printf(TEXT("the PrePhysics handler precedes the PostPhysics one on every replayed frame\n%s"), *ClientProbe->Dump()), bOrdered);
		});

		It("two subscriptions run twice", [this]()
		{
			const UCadenceSubsystem* ClientCadence = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestNotNull(TEXT("client Cadence"), ClientCadence))
			{
				return;
			}

			// Two registrations of one function on one object: two ids on the server, two cells on the client.
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SubscribeSecondPredicts(verse::FExecutionContext::GetActiveContext()); });
			const bool bDoubled = Fixture.TickUntil([this]() { return ClientProbe->MaxRunsOnOneFrame(EPredictsTickKind::Predicts, false) == 2; }, 120);
			if (!TestTrue(FString::Printf(TEXT("the client runs the handler twice on a frame once the second registration arrived\n%s"), *ClientProbe->Dump()), bDoubled))
			{
				return;
			}
			const uint64 DoubledFrom = ClientCadence->GetCadenceFrameNumber() + 1;
			Fixture.Tick(60);
			// Frames since DoubledFrom: 60 under Variable Tick, about half under Fixed Tick, where a Cadence frame is a sub-tick.
			int32 FramesAdvanced = static_cast<int32>(ClientCadence->GetCadenceFrameNumber() + 1 - DoubledFrom);

			int32 ForwardFrames = 0;
			const bool bForwardTwice = ClientProbe->RunsPerFrameEqual(EPredictsTickKind::Predicts, false, DoubledFrom, 2, ForwardFrames);
			TestTrue(FString::Printf(TEXT("exactly two forward runs on every frame since the second registration arrived (%d of %d frames)\n%s"), ForwardFrames, FramesAdvanced, *ClientProbe->Dump()), bForwardTwice && ForwardFrames == FramesAdvanced && FramesAdvanced > 0);
			// Fixed Tick resimulates on corrections rather than every frame, so a replay past DoubledFrom may take longer than the 60 ticks.
			int32 ResimulatedFrames = 0;
			Fixture.TickUntil([this, DoubledFrom, &ResimulatedFrames]()
			{
				ClientProbe->ResimulatedRunsPerResimEqual(EPredictsTickKind::Predicts, EPredictsTickKind::Heartbeat, DoubledFrom, 2, ResimulatedFrames);
				return ResimulatedFrames > 0;
			}, 300);
			const bool bResimulatedTwice = ClientProbe->ResimulatedRunsPerResimEqual(EPredictsTickKind::Predicts, EPredictsTickKind::Heartbeat, DoubledFrom, 2, ResimulatedFrames);
			TestTrue(FString::Printf(TEXT("two runs per replay of every frame since then, the heartbeat counting the replays (%d frames)\n%s"), ResimulatedFrames, *ClientProbe->Dump()), bResimulatedTwice && ResimulatedFrames > 0);

			// The server cancels the second registration alone:
			// the client drops to one run per frame, the first registration untouched.
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->CancelSecondPredicts(verse::FExecutionContext::GetActiveContext()); });
			const bool bSingled = Fixture.TickUntil([this, ClientCadence]() { return ClientProbe->RunsOnFrame(EPredictsTickKind::Predicts, false, ClientCadence->GetCadenceFrameNumber()) == 1; }, 120);
			if (!TestTrue(FString::Printf(TEXT("the client runs the handler once per frame once the cancel arrived\n%s"), *ClientProbe->Dump()), bSingled))
			{
				return;
			}
			const uint64 SingledFrom = ClientCadence->GetCadenceFrameNumber() + 1;
			Fixture.Tick(60);
			FramesAdvanced = static_cast<int32>(ClientCadence->GetCadenceFrameNumber() + 1 - SingledFrom);

			ForwardFrames = 0;
			const bool bForwardOnce = ClientProbe->RunsPerFrameEqual(EPredictsTickKind::Predicts, false, SingledFrom, 1, ForwardFrames);
			TestTrue(FString::Printf(TEXT("exactly one forward run on every frame since the cancel arrived (%d of %d frames)\n%s"), ForwardFrames, FramesAdvanced, *ClientProbe->Dump()), bForwardOnce && ForwardFrames == FramesAdvanced && FramesAdvanced > 0);
			ResimulatedFrames = 0;
			Fixture.TickUntil([this, SingledFrom, &ResimulatedFrames]()
			{
				ClientProbe->ResimulatedRunsPerResimEqual(EPredictsTickKind::Predicts, EPredictsTickKind::Heartbeat, SingledFrom, 1, ResimulatedFrames);
				return ResimulatedFrames > 0;
			}, 300);
			const bool bResimulatedOnce = ClientProbe->ResimulatedRunsPerResimEqual(EPredictsTickKind::Predicts, EPredictsTickKind::Heartbeat, SingledFrom, 1, ResimulatedFrames);
			TestTrue(FString::Printf(TEXT("one run per replay of every frame since then, the heartbeat counting the replays (%d frames)\n%s"), ResimulatedFrames, *ClientProbe->Dump()), bResimulatedOnce && ResimulatedFrames > 0);
		});

		// A plain Verse object the probe creates, no native class and no entity, subscribes its own <predicts> handler:
		// Predicts creates it on the client and delivers the handler there, and its predicted count advances on both sides.
		It("owned pure object runs", [this]()
		{
			auto OwnedTicksOn = [this](UWorld* World, verse::predicts_tick_events_probe* Probe) -> int64
			{
				int64 Ticks = 0;
				CallOn(World, [&Ticks, Probe]() { Ticks = Probe->OwnedTicks(verse::FExecutionContext::GetActiveContext()).Get(0); });
				return Ticks;
			};

			// The object and its count reach the client with Predicts' next delivery.
			const bool bClientCounts = Fixture.TickUntil([this, &OwnedTicksOn]() { return OwnedTicksOn(Fixture.ClientContext.World, ClientProbe) > 0; }, MaxSetupTicks);
			if (!TestTrue(FString::Printf(TEXT("the client has the owned object and its count within %d ticks"), MaxSetupTicks), bClientCounts))
			{
				return;
			}

			const int64 ServerBefore = OwnedTicksOn(Fixture.ServerContext.World, ServerProbe);
			const int64 ClientBefore = OwnedTicksOn(Fixture.ClientContext.World, ClientProbe);
			Fixture.Tick(60);
			TestTrue(TEXT("the server ran the owned object's handler"), OwnedTicksOn(Fixture.ServerContext.World, ServerProbe) > ServerBefore);
			TestTrue(TEXT("the client's count of the owned object advanced"), OwnedTicksOn(Fixture.ClientContext.World, ClientProbe) > ClientBefore);

			// Predicts delivered the handler to the client's PrePhysics with its Self resolved to the client's copy of the object.
			// The counts name the link that broke when it did not:
			// the server's registration, the delivery, or the client's resolution.
			auto IsOwned = [](const UObject* Self)
			{
				return Self != nullptr && Self->GetClass()->GetName().Replace(TEXT("__"), TEXT("_")).Contains(TEXT("owned_tick_subscriber"));
			};
			const verse::tick_events* ServerTickEvents = verse::tick_events::FindForWorld(Fixture.ServerContext.World);
			const verse::execution_listenable* ServerPrePhysics = ServerTickEvents != nullptr ? ServerTickEvents->GetPhaseListenable(TG_PrePhysics) : nullptr;
			const verse::tick_events* ClientTickEvents = verse::tick_events::FindForWorld(Fixture.ClientContext.World);
			const verse::execution_listenable* ClientPrePhysics = ClientTickEvents != nullptr ? ClientTickEvents->GetPhaseListenable(TG_PrePhysics) : nullptr;
			ENTITY_TEST_NOT_NULL(TEXT("the server world's PrePhysics listenable"), ServerPrePhysics);
			ENTITY_TEST_NOT_NULL(TEXT("the client world's PrePhysics listenable"), ClientPrePhysics);
			int32 ServerPredictsSubscriptions = 0;
			int32 ServerOwnedSubscriptions = 0;
			int32 ServerOwnedRegistered = 0;
			ServerPrePhysics->ForEachPredictsSubscription([&](const verse::execution_subscription& Subscription)
			{
				++ServerPredictsSubscriptions;
				if (IsOwned(Subscription.GetPredictsSelf()))
				{
					++ServerOwnedSubscriptions;
					ServerOwnedRegistered += Subscription.GetPredictsFuncID().IsValid() ? 1 : 0;
				}
			});
			// Asked from inside a client forward frame, where the tick subsystem asks the same of Predicts.
			bClientNode = false;
			bContextValid = false;
			ClientDelivered = -1;
			ClientResolved = 0;
			ClientOwned = 0;
			ClientProbe->OnForwardPostRun = [this, ClientPrePhysics, IsOwned]()
			{
				FVersePredictsNode ClientNode;
				const FVersePredictsID Context = VersePredicts().ObjectIdOf(ClientPrePhysics, &ClientNode);
				bClientNode = ClientNode.IsClient();
				bContextValid = Context.IsValid();
				ClientDelivered = VersePredicts().ClientNumPredictsFuncsInContext(ClientNode, Context);
				ClientResolved = 0;
				ClientOwned = 0;
				VersePredicts().ClientForEachPredictsFuncInContext(ClientNode, Context, [this, IsOwned](UObject* SelfObject)
				{
					++ClientResolved;
					ClientOwned += IsOwned(SelfObject) ? 1 : 0;
				});
			};
			Fixture.TickUntil([this]() { return ClientDelivered >= 0; }, 30);
			ClientProbe->OnForwardPostRun = nullptr;
			TestTrue(FString::Printf(TEXT("a delivered PrePhysics function has the owned object as its Self: server <predicts> subscriptions %d, the owned object's %d (%d registered with Predicts); client node %d, context valid %d, delivered %d, resolvable %d, the owned object's %d"),
				ServerPredictsSubscriptions, ServerOwnedSubscriptions, ServerOwnedRegistered, bClientNode ? 1 : 0, bContextValid ? 1 : 0, ClientDelivered, ClientResolved, ClientOwned), ClientOwned > 0);
		});
	});
}

} // namespace CadenceSceneGraphTests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
