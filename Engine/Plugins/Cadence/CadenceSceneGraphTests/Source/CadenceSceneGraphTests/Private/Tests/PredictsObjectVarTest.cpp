// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PredictsObjectVarProbe.h"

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
#include "SceneGraphNetAPI.h"
#include "SimulationEntity.h"
#include "Tests/EnsureScope.h"
#include "Tests/NetTestHelpers.h"
#include "TransformEntityComponent.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseExecution.h"
#include "VerseVM/VVMVerseClass.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace CadenceSceneGraphTests
{

/** A <predicts> var that references an object is cached for resimulation: a reference in sync is captured and keeps its object while the client replays, a reference the server changed reaches the client and is what a later correction restores, a reference the client alone changed goes back to the server's object, and a reference to an object that is garbage or collected is restored as null and stays null. */
BEGIN_DEFINE_CADENCE_SPEC(FPredictsObjectVarTest, UE::Cadence::Tests::FWorldsSpecBase, "Cadence.SceneGraph.PredictsObjectVar", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;

	verse::entity* ServerEntity = nullptr;
	verse::predicts_object_var_probe* ServerProbe = nullptr;
	verse::predicts_object_var_probe* ClientProbe = nullptr;

	/** What the probe's Target, Other and Decoy vars reference once the client holds the server's values. Compared, never dereferenced: a test marks ClientTarget as garbage. */
	UObject* ServerTarget = nullptr;
	UObject* ClientTarget = nullptr;
	UObject* ClientOther = nullptr;
	UObject* ClientDecoy = nullptr;

	/** Game-thread resims of the client's world that replayed at least one frame, since the worlds were set up. */
	int32 ClientReplays = 0;
	FDelegateHandle ResimHandle;

	static constexpr int32 MaxSetupTicks = 300;
	/** Frames each side holds its packets back under Cadence, so a received state lands on a frame the client has already left. */
	static constexpr uint32 LagFrames = 4;
	/** How long a change the server made may take to reach the client's head: the lag both ways and the payload interval on top. */
	static constexpr int32 MaxCorrectionTicks = 150;
	static constexpr int32 NumNudges = 12;
	static constexpr int32 TicksPerNudge = 10;

	virtual bool SetUpWorlds() override
	{
		Fixture.LagFrames = LagFrames;
		ServerEntity = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		ServerTarget = nullptr;
		ClientTarget = nullptr;
		ClientOther = nullptr;
		ClientDecoy = nullptr;
		ClientReplays = 0;

		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		if (!TestNotNull(TEXT("Verse.Predicts.Enabled cvar exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"))))
		{
			return false;
		}
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);
		Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);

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
			/** Replicated, so the client owns the probe object a replicated <predicts> handler's Self resolves to. */
			UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerEntity);
			ServerEntity->CreateComponentNative<verse::transform_component>();
			ServerProbe = ServerEntity->CreateComponentNative<verse::predicts_object_var_probe>();
			if (!TestNotNull(TEXT("Fixture setup: the probe"), ServerProbe))
			{
				return false;
			}
		}
		/** The heartbeat keeps payloads arriving for the probe. The client's var source starts its server state from the first one it consumes, which has to land while the client's references still agree with the server's. */
		CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), true); });

		if (!TestTrue(FString::Printf(TEXT("Fixture setup: Cadence engaged on the server and the client within %d ticks"), MaxSetupTicks), Fixture.TickUntilEngaged(MaxSetupTicks)))
		{
			return false;
		}

		ResimHandle = UE::Cadence::Reports::OnResim().AddLambda([this](const FCadenceResimReport& Report)
		{
			if (Fixture.ClientContext.World != nullptr && Report.World == Fixture.ClientContext.World && Report.ReplayedFrames > 0)
			{
				++ClientReplays;
			}
		});

		/** The entity must replicate, Predicts must deliver the handler and the client must have run it. */
		const bool bClientReady = Fixture.TickUntil([this]()
		{
			FindClientProbe();
			return ClientProbe != nullptr && ReadHeartbeat(Fixture.ClientContext.World, ClientProbe) > 0;
		}, MaxSetupTicks);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: the client has the probe and runs its <predicts> handler within %d ticks"), MaxSetupTicks), bClientReady))
		{
			return false;
		}

		/** Past the first corrections after engaging, and past the first payloads the client's var source consumed. */
		Fixture.Tick(60);

		ServerTarget = ReadReference(ServerProbe, "Target");
		ClientTarget = ReadReference(ClientProbe, "Target");
		ClientOther = ReadReference(ClientProbe, "Other");
		ClientDecoy = ReadReference(ClientProbe, "Decoy");
		const bool bThreeObjects = ClientTarget != nullptr && ClientOther != nullptr && ClientDecoy != nullptr && ClientTarget != ClientOther && ClientTarget != ClientDecoy && ClientOther != ClientDecoy;
		if (!TestTrue(TEXT("Fixture setup: Target, Other and Decoy are object-reference <predicts> vars, and reference three objects on the client"), ServerTarget != nullptr && bThreeObjects))
		{
			return false;
		}
		const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		return TestTrue(TEXT("Fixture setup: the client tracks the probe's <predicts> vars"), ClientStateCache != nullptr && ClientStateCache->IsTracked(ClientProbe));
	}

	void FindClientProbe()
	{
		if (ClientProbe != nullptr || ServerEntity == nullptr || !Fixture.TestWorld.IsValid())
		{
			return;
		}
		verse::entity* ClientEntity = Cast<verse::entity>(Fixture.TestWorld->FindReplicatedObjectOnClient(ServerEntity, Fixture.ClientId));
		ClientProbe = ClientEntity != nullptr ? ClientEntity->GetComponentByType<verse::predicts_object_var_probe>() : nullptr;
	}

	/** Runs Call under World's GWorld and simulation entity scope, the way a spec reaches a probe's native-callable. */
	void CallOn(UWorld* World, TFunctionRef<void()> Call)
	{
		UE::Cadence::Tests::FScopedGWorld ScopedGWorld(World);
		verse::simulation_entity* Sim = ASimulationEntity::GetSimulationEntity(World, World->PersistentLevel);
		UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), Sim);
		Call();
	}

	void SetSwapOnClient(bool bSwap)
	{
		CallOn(Fixture.ServerContext.World, [this, bSwap]() { ServerProbe->SetSwapOnClient(verse::FExecutionContext::GetActiveContext(), bSwap); });
	}

	int64 ReadHeartbeat(UWorld* World, verse::predicts_object_var_probe* Probe)
	{
		int64 Value = 0;
		CallOn(World, [Probe, &Value]() { Value = Probe->ReadHeartbeat(verse::FExecutionContext::GetActiveContext()).Get(0); });
		return Value;
	}

	int64 ReadServerNudges(UWorld* World, verse::predicts_object_var_probe* Probe)
	{
		int64 Value = 0;
		CallOn(World, [Probe, &Value]() { Value = Probe->ReadServerNudges(verse::FExecutionContext::GetActiveContext()).Get(0); });
		return Value;
	}

	/** The object Probe's <predicts> var VarName references; null when it references none, or when the var is not an object reference. */
	static UObject* ReadReference(const verse::predicts_object_var_probe* Probe, const ANSICHAR* VarName)
	{
		const UObject* Container = Probe;
		const UVerseClass* Class = Container != nullptr ? Cast<UVerseClass>(Container->GetClass()) : nullptr;
		const FPredictsVarInfo* Var = Class != nullptr ? Class->FindPredictsVar(FAnsiString(VarName)) : nullptr;
		const FObjectProperty* Property = Var != nullptr ? CastField<FObjectProperty>(Class->FindPropertyByName(Var->PropertyName)) : nullptr;
		return Property != nullptr ? Property->GetObjectPropertyValue_InContainer(Container) : nullptr;
	}

#if WITH_CHAOS_VISUAL_DEBUGGER
	/**
	 * The value the visual debugger's decoder reads for the client probe's var VarName from the newest capture the client's state cache holds of
	 * the probe. Empty when the cache holds no capture, when the capture does not decode, or when it has no var of that name.
	 */
	FString ReadCapturedVarText(const TCHAR* VarName)
	{
		const UCadenceStateCacheSubsystem* ClientStateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		if (ClientStateCache == nullptr)
		{
			return FString();
		}

		/** The newest capture is the one the last frame left, a frame past the head; a frame between two time-spaced captures has none of its own. */
		constexpr uint64 MaxFramesBack = 8;
		const uint64 NewestFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1;
		TArray<uint8> Capture;
		for (uint64 FramesBack = 0; FramesBack <= MaxFramesBack && FramesBack <= NewestFrame && Capture.IsEmpty(); ++FramesBack)
		{
			if (!ClientStateCache->ReadOpaqueState(ClientProbe, NewestFrame - FramesBack, Capture))
			{
				Capture.Reset();
			}
		}

		TArray<FCadenceVDPredictsVar> Vars;
		if (Capture.IsEmpty() || !UE::Cadence::VD::DecodePredictsVars(*ClientProbe, Capture, Vars))
		{
			return FString();
		}
		const FCadenceVDPredictsVar* Var = Vars.FindByPredicate([VarName](const FCadenceVDPredictsVar& Candidate) { return Candidate.Name == VarName; });
		return Var != nullptr && Var->Kind == ECadenceVDPredictsVarKind::Object ? Var->Value : FString();
	}
#endif // WITH_CHAOS_VISUAL_DEBUGGER

	/**
	 * Has the server change a var the client cannot predict NumNudges times, TicksPerNudge frames apart, then ticks until the client holds every
	 * change and TicksPerNudge frames more, running CheckFrame after every frame. Each change reaches the client as a state it did not predict:
	 * the client rewinds to the frame the state landed on and replays, restoring the probe's references on the way. False, the error added,
	 * when the client does not come to hold every change.
	 */
	bool NudgeServerAndTick(TFunctionRef<void()> CheckFrame)
	{
		auto&& TickAndCheck = [this, &CheckFrame](int32 NumTicks)
		{
			Fixture.TickUntil([&CheckFrame]()
			{
				CheckFrame();
				return false;
			}, NumTicks);
		};

		for (int32 Nudge = 0; Nudge < NumNudges; ++Nudge)
		{
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->NudgeServer(verse::FExecutionContext::GetActiveContext()); });
			TickAndCheck(TicksPerNudge);
		}

		const bool bNudgesArrived = Fixture.TickUntil([this, &CheckFrame]()
		{
			CheckFrame();
			return ReadServerNudges(Fixture.ClientContext.World, ClientProbe) == NumNudges;
		}, MaxCorrectionTicks);

		/** The last change has landed: these frames follow the replay it caused. */
		TickAndCheck(TicksPerNudge);
		return TestTrue(FString::Printf(TEXT("the client holds all %d server nudges within %d more frames"), NumNudges, MaxCorrectionTicks), bNudgesArrived);
	}

	/** Has the client's handler point Target at Decoy's object, where the server never points it. False, the error added, when it did not within 120 frames. */
	bool SwapTargetOnClient()
	{
		SetSwapOnClient(true);
		const bool bSwapped = Fixture.TickUntil([this]() { return ReadReference(ClientProbe, "Target") == ClientDecoy; }, 120);
		return TestTrue(TEXT("the client's handler pointed Target at Decoy's object within 120 frames"), bSwapped);
	}

	/** Marks the client's first Target object as garbage once no var on the client references it and, when bCollectGarbage, has a garbage collection free it. Then has the server's state come back, and checks that the client's Target is null and stays null. */
	void TestGarbageTargetRestoresNull(bool bCollectGarbage)
	{
		if (!SwapTargetOnClient())
		{
			return;
		}

		/** No var on the client references the server's Target now; Predicts alone holds the object, as it holds one the server has let go of until it is collected. */
		const TWeakObjectPtr<UObject> FirstTarget(ClientTarget);
		ClientTarget->MarkAsGarbage();
		ClientTarget = nullptr;
		if (bCollectGarbage)
		{
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			if (!TestTrue(TEXT("the garbage collection freed the client's first Target object"), FirstTarget.Get(/*bEvenIfGarbage*/ true) == nullptr))
			{
				return;
			}
		}

		SetSwapOnClient(false);
		const bool bRestoredNull = Fixture.TickUntil([this]() { return ReadReference(ClientProbe, "Target") == nullptr; }, MaxCorrectionTicks);
		if (!TestTrue(FString::Printf(TEXT("the client's Target is null within %d frames: the server's object is gone on the client"), MaxCorrectionTicks), bRestoredNull))
		{
			return;
		}

		/** Every capture from here on is taken with Target null, and each nudge has the client rewind to one of them and replay. */
		bool bStayedNull = true;
		NudgeServerAndTick([this, &bStayedNull]()
		{
			bStayedNull = bStayedNull && ReadReference(ClientProbe, "Target") == nullptr && ReadReference(ClientProbe, "Other") == ClientOther && ReadReference(ClientProbe, "Decoy") == ClientDecoy;
		});
		TestTrue(TEXT("Target stayed null, and Other and Decoy kept their objects, on the client after every later frame"), bStayedNull);
	}

	void TearDownWorlds()
	{
		UE::Cadence::Reports::OnResim().Remove(ResimHandle);
		ResimHandle.Reset();
		/** Shutting the worlds down cancels the probe's subscription outside a server GWorld scope, which Predicts ensures on (see PredictsInputDispatchTest). */
		FEnsureScope IgnoreTeardownUnregisterEnsure([](const FEnsureHandlerArgs& Args)
		{
			return FCStringAnsi::Strstr(Args.Expression, "IsServerWorld(GWorld)") != nullptr;
		});
		ServerEntity = nullptr;
		ServerProbe = nullptr;
		ClientProbe = nullptr;
		ServerTarget = nullptr;
		ClientTarget = nullptr;
		ClientOther = nullptr;
		ClientDecoy = nullptr;
		Fixture.TearDown();
		/** Predicts keeps per-client state with no per-world cleanup, so drop it or the destroyed test worlds leak. */
		VersePredicts().ResetAllDataAndCallbacks();
		SetupNetTests.AfterEach();
	}

END_DEFINE_CADENCE_SPEC(FPredictsObjectVarTest)

void FPredictsObjectVarTest::Define()
{
	AfterEach([this]()
	{
		TearDownWorlds();
	});

	DefineForEachCadenceMode([this]()
	{
		It("a reference in sync is captured and keeps its object while the client replays", [this]()
		{
			ClientReplays = 0;
			bool bReferencesHeld = true;
			NudgeServerAndTick([this, &bReferencesHeld]()
			{
				bReferencesHeld = bReferencesHeld && ReadReference(ClientProbe, "Target") == ClientTarget && ReadReference(ClientProbe, "Other") == ClientOther && ReadReference(ClientProbe, "Decoy") == ClientDecoy;
			});
			TestTrue(TEXT("Target, Other and Decoy referenced the same three objects on the client after every frame"), bReferencesHeld);
			TestTrue(TEXT("the client rewound and replayed frames while the references were watched"), ClientReplays > 0);

#if WITH_CHAOS_VISUAL_DEBUGGER
			/** The capture a rewind restores from holds the references themselves, read here the way the visual debugger reads a capture. */
			const FString CapturedTarget = ReadCapturedVarText(TEXT("Target"));
			const FString CapturedOther = ReadCapturedVarText(TEXT("Other"));
			TestTrue(FString::Printf(TEXT("the client's newest capture of the probe holds Target's object (read \"%s\", the object is %s)"), *CapturedTarget, *ClientTarget->GetName()),
				!CapturedTarget.IsEmpty() && CapturedTarget != TEXT("None") && ClientTarget->GetName().EndsWith(CapturedTarget));
			TestTrue(FString::Printf(TEXT("and Other's object (read \"%s\", the object is %s)"), *CapturedOther, *ClientOther->GetName()),
				!CapturedOther.IsEmpty() && CapturedOther != TEXT("None") && ClientOther->GetName().EndsWith(CapturedOther));
			TestTrue(TEXT("and the two captured references differ"), CapturedTarget != CapturedOther);
#endif // WITH_CHAOS_VISUAL_DEBUGGER
		});

		It("a reference the server changes reaches the client and is what a correction restores", [this]()
		{
			/** The server's payload carries Target itself. */
			CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SwapOnServer(verse::FExecutionContext::GetActiveContext()); });
			const bool bFollowed = Fixture.TickUntil([this]() { return ReadReference(ClientProbe, "Target") == ClientOther; }, MaxCorrectionTicks);
			if (!TestTrue(FString::Printf(TEXT("the client's Target references Other's object within %d frames of the server's change"), MaxCorrectionTicks), bFollowed))
			{
				return;
			}

			/** A correction puts back the server state the client's var source holds. Had the source not taken the received reference into it, undoing the client's own change would bring back Target's first object. */
			if (!SwapTargetOnClient())
			{
				return;
			}
			SetSwapOnClient(false);
			const bool bCorrected = Fixture.TickUntil([this]() { return ReadReference(ClientProbe, "Target") != ClientDecoy; }, MaxCorrectionTicks);
			TestTrue(FString::Printf(TEXT("the client's own change to Target was undone within %d frames"), MaxCorrectionTicks), bCorrected);
			TestTrue(TEXT("and Target went back to Other's object, where the server had pointed it"), ReadReference(ClientProbe, "Target") == ClientOther);

			bool bReferencesHeld = true;
			NudgeServerAndTick([this, &bReferencesHeld]()
			{
				bReferencesHeld = bReferencesHeld && ReadReference(ClientProbe, "Target") == ClientOther && ReadReference(ClientProbe, "Other") == ClientOther && ReadReference(ClientProbe, "Decoy") == ClientDecoy;
			});
			TestTrue(TEXT("Target and Other referenced Other's object on the client after every later frame"), bReferencesHeld);
			TestTrue(TEXT("the server's Target references the server's Other, not its first object"), ReadReference(ServerProbe, "Target") == ReadReference(ServerProbe, "Other") && ReadReference(ServerProbe, "Target") != ServerTarget);
		});

		It("a reference only the client changes goes back to the server's object", [this]()
		{
			if (!SwapTargetOnClient())
			{
				return;
			}

			/** The server's payload carries the cleared flag alone; Target comes back from the server state the client's var source holds. */
			SetSwapOnClient(false);
			const bool bCorrected = Fixture.TickUntil([this]() { return ReadReference(ClientProbe, "Target") == ClientTarget; }, MaxCorrectionTicks);
			TestTrue(FString::Printf(TEXT("the client's Target references the server's object again within %d frames"), MaxCorrectionTicks), bCorrected);
			TestTrue(TEXT("the server's Target never changed"), ReadReference(ServerProbe, "Target") == ServerTarget);
		});

		It("a reference whose object is garbage is restored as null and stays null", [this]()
		{
			TestGarbageTargetRestoresNull(/*bCollectGarbage*/ false);
		});

		It("a reference whose object is collected is restored as null and stays null", [this]()
		{
			TestGarbageTargetRestoresNull(/*bCollectGarbage*/ true);
		});
	});
}

/**
 * A <predicts> handler that keeps a reference to an entity asks IsInScene before it reads the entity. The entity has a stable name, so a client keeps its
 * own instance of it: a valid object that loses its components once the server removed the entity from the scene, and that would read as the identity.
 * The check holds on both sides while the entity is in the scene, and fails on both once the server removed it with the reference kept. Once the server
 * added an entity back, under another parent, the check holds again on both sides, asked through a reference or by a handler about the entity its own
 * component is on.
 */
BEGIN_DEFINE_CADENCE_SPEC(FPredictsEntityInSceneTest, FPredictsObjectVarTest, "Cadence.SceneGraph.PredictsObjectVar", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	/** The entity the probe's EntityTarget var references on the server, and the client's own instance of it, which replication binds the server's to. */
	verse::entity* ServerReferenced = nullptr;
	verse::entity* ClientReferenced = nullptr;

	/** The entity a test places with the level under the referenced entity, and the probe placed on it: the server's, and the client's own instances, which replication binds the server's to. */
	verse::entity* ServerPlaced = nullptr;
	verse::predicts_object_var_probe* ServerPlacedProbe = nullptr;
	verse::entity* ClientPlaced = nullptr;
	verse::predicts_object_var_probe* ClientPlacedProbe = nullptr;
	/** The client's copies of the two once the server moved the entity. */
	verse::entity* ClientReadded = nullptr;
	verse::predicts_object_var_probe* ClientReaddedProbe = nullptr;
	/** The server's entity is in no parent between its removal and its return, and replication lets go of the client's own instances: a test reads all three after that. */
	TStrongObjectPtr<verse::entity> ServerPlacedKept;
	TStrongObjectPtr<verse::entity> ClientPlacedKept;
	TStrongObjectPtr<verse::predicts_object_var_probe> ClientPlacedProbeKept;

	/** A child entity a test places with the level under the placed entity, and the probe placed on it: the server's, the client's own instances, and the client's copies once the server added the placed entity back under another parent. */
	verse::entity* ServerChild = nullptr;
	verse::predicts_object_var_probe* ServerChildProbe = nullptr;
	verse::entity* ClientChild = nullptr;
	verse::predicts_object_var_probe* ClientChildProbe = nullptr;
	verse::entity* ClientChildReadded = nullptr;
	verse::predicts_object_var_probe* ClientChildReaddedProbe = nullptr;
	TStrongObjectPtr<verse::entity> ClientChildKept;
	TStrongObjectPtr<verse::predicts_object_var_probe> ClientChildProbeKept;

	/** Server time the worlds are given to bring a state about. */
	static constexpr double MaxSetupSeconds = 5.0;
	/** Server time the client's runs are counted over once its instance of the entity left the scene. */
	static constexpr double ObservationSeconds = 1.5;
	/** Server time between two changes the server makes to a var the client cannot predict. */
	static constexpr double NudgeSeconds = 0.15;
	/** Server time the placed entity is left out of the scene before the server adds it back. */
	static constexpr double OutOfSceneSeconds = 2.0;

	/** What the placed probe does with its handler's subscription when its simulation ends. */
	enum class ETickOnEnd
	{
		Cancel,
		Keep
	};

	/** What the placed entity is to replication before a test moves it. */
	enum class EPlacedAs
	{
		/** Placed with the level: its name is stable for networking, and the client has instances of its own of the entity and of its probe. */
		LevelEntity,
		/** Spawned by the server: the client holds the copies replication made, which Predicts tells by their Iris handles. */
		Spawned
	};

	/** How the server moves the placed entity: under another parent, or out of the parent it has and back under it. */
	enum class EMove
	{
		/** Removed from its parent, left out of the scene for OutOfSceneSeconds, then added under the other parent. */
		RemoveThenAdd,
		/** Added under the other parent while it is in the scene: one call, with no removal by the test and no wait. */
		Direct,
		/** Removed from its parent, left out of the scene for OutOfSceneSeconds, then added back under that parent. */
		RemoveThenAddBack,
		/** Removed from its parent and added back under it in the same frame: two calls, with no tick between them. */
		RemoveAndAddBack
	};

	/** Seconds the server world has simulated. Every wait and every count here is written against it: ticks and frames differ between the two sides. */
	double ServerSeconds() const
	{
		return Fixture.ServerContext.World->GetTimeSeconds();
	}

	/**
	 * Ticks the worlds until the server clock advanced by Seconds, the server changing a var the client cannot predict every NudgeSeconds: each change
	 * reaches the client as a state it did not predict, which it rewinds to and replays from.
	 */
	void TickForSecondsNudgingServer(double Seconds)
	{
		const double Until = ServerSeconds() + Seconds;
		double NextNudge = ServerSeconds();
		for (int32 Guard = MaxTicksFor(Seconds); ServerSeconds() < Until && Guard > 0; --Guard)
		{
			if (ServerSeconds() >= NextNudge)
			{
				CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->NudgeServer(verse::FExecutionContext::GetActiveContext()); });
				NextNudge += NudgeSeconds;
			}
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

	/** A bound on the ticks Seconds can take at the shortest frames, so a stalled clock ends a wait instead of hanging it. */
	static int32 MaxTicksFor(double Seconds)
	{
		return static_cast<int32>(Seconds / UE::Cadence::Tests::FFrameTimes::MinSeconds) + 60;
	}

	/**
	 * The object-var worlds, then the referenced entity: the client's instance first, so replication binds the server's to it instead of creating another,
	 * and the server's probe pointed at the server's. False, the error added, when a part did not come about.
	 */
	virtual bool SetUpWorlds() override
	{
		ServerReferenced = nullptr;
		ClientReferenced = nullptr;
		ForgetPlacedEntity();
		/** The object-var worlds come about under equal frames, as for the specs they were written for. */
		Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::Fixed);
		if (!FPredictsObjectVarTest::SetUpWorlds())
		{
			return false;
		}
		/** From here on the server and the client draw their frame times separately, as two processes do. */
		Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::VariableIndependent);

		static const FName ReferencedName("PredictsReferencedEntity");
		UWorld* ServerWorld = Fixture.ServerContext.World;
		UWorld* ClientWorld = Fixture.ClientContext.World;
		{
			UE::Cadence::Tests::FScopedGWorld ClientGWorld(ClientWorld);
			verse::simulation_entity* ClientSim = ASimulationEntity::GetSimulationEntity(ClientWorld, ClientWorld->PersistentLevel);
			if (ClientSim == nullptr)
			{
				AddError(TEXT("Fixture setup: the client's simulation entity"));
				return false;
			}
			ClientReferenced = NewObject<verse::predicts_object_var_stable_entity>(ClientWorld, ReferencedName);
			ClientSim->AddEntitiesNative({ ClientReferenced });
		}
		{
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(ServerWorld);
			verse::simulation_entity* ServerSim = ASimulationEntity::GetSimulationEntity(ServerWorld, ServerWorld->PersistentLevel);
			if (ServerSim == nullptr)
			{
				AddError(TEXT("Fixture setup: the server's simulation entity"));
				return false;
			}
			ServerReferenced = NewObject<verse::predicts_object_var_stable_entity>(ServerWorld, ReferencedName);
			ServerReferenced->CreateComponentNative<verse::replication_component>();
			ServerReferenced->CreateComponentNative<verse::transform_component>();
			ServerSim->AddEntitiesNative({ ServerReferenced });
		}
		const bool bBound = TickUntilWithin([this]()
		{
			return Fixture.TestWorld->FindReplicatedObjectOnClient(ServerReferenced, Fixture.ClientId) == ClientReferenced && ClientReferenced->IsInScene();
		}, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("Fixture setup: replication bound the server's entity to the client's own instance, in the scene, within %.0f s"), MaxSetupSeconds), bBound))
		{
			return false;
		}

		CallOn(ServerWorld, [this]() { ServerProbe->SetEntityTarget(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerReferenced)); });
		return true;
	}

	/** Lets go of the placed entity, of its probe and of the client's instances and copies of them. */
	void ForgetPlacedEntity()
	{
		ServerPlaced = nullptr;
		ServerPlacedProbe = nullptr;
		ClientPlaced = nullptr;
		ClientPlacedProbe = nullptr;
		ClientReadded = nullptr;
		ClientReaddedProbe = nullptr;
		ServerPlacedKept.Reset();
		ClientPlacedKept.Reset();
		ClientPlacedProbeKept.Reset();
		ServerChild = nullptr;
		ServerChildProbe = nullptr;
		ClientChild = nullptr;
		ClientChildProbe = nullptr;
		ClientChildReadded = nullptr;
		ClientChildReaddedProbe = nullptr;
		ClientChildKept.Reset();
		ClientChildProbeKept.Reset();
	}

	/**
	 * Places an entity with the level, and a probe on it: named alike and flagged as loaded on both sides, so each side holds its own instances and
	 * replication binds the server's to the client's. With bWithChild, a child entity and a probe on it are placed under the entity the same way.
	 * The handlers stay unsubscribed. False, the error added, when a part did not come about.
	 */
	bool PlaceEntityWithProbe(bool bWithChild = false)
	{
		static const FName PlacedEntityName("PredictsPlacedEntity");
		static const FName PlacedProbeName("PredictsPlacedProbe");
		static const FName ChildEntityName("PredictsPlacedChild");
		static const FName ChildProbeName("PredictsPlacedChildProbe");

		/** The parent is the outer from the start: an entity added under a parent that is not its outer is renamed and loses the flag. The client's instances first, so replication finds them. */
		bool bClientProbesAdded = false;
		{
			UE::Cadence::Tests::FScopedGWorld ClientGWorld(Fixture.ClientContext.World);
			ClientPlaced = NewObject<verse::entity>(ClientReferenced, PlacedEntityName);
			ClientPlaced->SetFlags(RF_WasLoaded);
			ClientPlacedProbe = NewObject<verse::predicts_object_var_probe>(ClientPlaced, PlacedProbeName);
			ClientPlacedProbe->SetFlags(RF_WasLoaded);
			bClientProbesAdded = ClientPlaced->AddComponentsNative({ ClientPlacedProbe });
			if (bWithChild)
			{
				ClientChild = NewObject<verse::entity>(ClientPlaced, ChildEntityName);
				ClientChild->SetFlags(RF_WasLoaded);
				ClientChildProbe = NewObject<verse::predicts_object_var_probe>(ClientChild, ChildProbeName);
				ClientChildProbe->SetFlags(RF_WasLoaded);
				bClientProbesAdded = ClientChild->AddComponentsNative({ ClientChildProbe }) && bClientProbesAdded;
				ClientPlaced->AddEntitiesNative({ ClientChild });
			}
			ClientReferenced->AddEntitiesNative({ ClientPlaced });
		}
		bool bServerProbesAdded = false;
		{
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			ServerPlaced = NewObject<verse::entity>(ServerReferenced, PlacedEntityName);
			ServerPlaced->SetFlags(RF_WasLoaded);
			ServerPlaced->CreateComponentNative<verse::replication_component>();
			ServerPlaced->CreateComponentNative<verse::transform_component>();
			ServerPlacedProbe = NewObject<verse::predicts_object_var_probe>(ServerPlaced, PlacedProbeName);
			ServerPlacedProbe->SetFlags(RF_WasLoaded);
			/**
			 * A header that reaches a client before its bridge knows the object's handle is resolved by the server's path. Both worlds are in one process
			 * here, where that path names the server's probe, so a first subscription waits until replication bound the client's instance.
			 */
			ServerPlacedProbe->bSubscribeOnBegin = false;
			bServerProbesAdded = ServerPlaced->AddComponentsNative({ ServerPlacedProbe });
			if (bWithChild)
			{
				ServerChild = NewObject<verse::entity>(ServerPlaced, ChildEntityName);
				ServerChild->SetFlags(RF_WasLoaded);
				ServerChild->CreateComponentNative<verse::replication_component>();
				ServerChild->CreateComponentNative<verse::transform_component>();
				ServerChildProbe = NewObject<verse::predicts_object_var_probe>(ServerChild, ChildProbeName);
				ServerChildProbe->SetFlags(RF_WasLoaded);
				ServerChildProbe->bSubscribeOnBegin = false;
				bServerProbesAdded = ServerChild->AddComponentsNative({ ServerChildProbe }) && bServerProbesAdded;
				ServerPlaced->AddEntitiesNative({ ServerChild });
			}
			ServerReferenced->AddEntitiesNative({ ServerPlaced });
		}
		ServerPlacedKept.Reset(ServerPlaced);
		ClientPlacedKept.Reset(ClientPlaced);
		ClientPlacedProbeKept.Reset(ClientPlacedProbe);
		ClientChildKept.Reset(ClientChild);
		ClientChildProbeKept.Reset(ClientChildProbe);
		if (!TestTrue(TEXT("each side added its instances of the placed probes to its instances of the placed entities"), bClientProbesAdded && bServerProbesAdded))
		{
			return false;
		}

		const bool bBound = TickUntilWithin([this, bWithChild]()
		{
			const bool bPlacedBound = Fixture.TestWorld->IsServerObjectReplicated(ServerPlaced) && Fixture.TestWorld->FindReplicatedObjectOnClient(ServerPlaced, Fixture.ClientId) == ClientPlaced
				&& Fixture.TestWorld->IsServerObjectReplicated(ServerPlacedProbe) && Fixture.TestWorld->FindReplicatedObjectOnClient(ServerPlacedProbe, Fixture.ClientId) == ClientPlacedProbe
				&& ClientPlaced->IsInScene();
			const bool bChildBound = !bWithChild || (Fixture.TestWorld->IsServerObjectReplicated(ServerChild) && Fixture.TestWorld->FindReplicatedObjectOnClient(ServerChild, Fixture.ClientId) == ClientChild
				&& Fixture.TestWorld->IsServerObjectReplicated(ServerChildProbe) && Fixture.TestWorld->FindReplicatedObjectOnClient(ServerChildProbe, Fixture.ClientId) == ClientChildProbe
				&& ClientChild->IsInScene());
			return bPlacedBound && bChildBound;
		}, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("replication bound the server's placed entity and its probe%s to the client's own instances, in the scene, within %.0f s: the server's entity %s, its probe %s"),
			bWithChild ? TEXT(", and its child and the child's probe,") : TEXT(""), MaxSetupSeconds,
			Fixture.TestWorld->IsServerObjectReplicated(ServerPlaced) ? TEXT("replicates") : TEXT("does not replicate"),
			Fixture.TestWorld->IsServerObjectReplicated(ServerPlacedProbe) ? TEXT("replicates") : TEXT("does not replicate")), bBound))
		{
			return false;
		}
		/** Level-placed objects carry a full name stable for networking, and Predicts follows them by their Iris handle like spawned ones. */
		return TestTrue(TEXT("the server's placed entities and their probes have a full name stable for networking, as what is placed in a level has"),
			ServerPlaced->IsFullNameStableForNetworking() && ServerPlacedProbe->IsFullNameStableForNetworking()
			&& (!bWithChild || (ServerChild->IsFullNameStableForNetworking() && ServerChildProbe->IsFullNameStableForNetworking())));
	}

	/**
	 * Spawns an entity under the referenced entity on the server, and a probe on it. Neither is flagged as loaded, so replication gives the client copies
	 * of both, and Predicts tells them by their Iris handles. The probe's handler stays unsubscribed. False, the error added, when a part did not come about.
	 */
	bool SpawnEntityWithProbe()
	{
		static const FName SpawnedEntityName("PredictsSpawnedEntity");
		static const FName SpawnedProbeName("PredictsSpawnedProbe");

		bool bServerProbeAdded = false;
		{
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			ServerPlaced = NewObject<verse::entity>(ServerReferenced, SpawnedEntityName);
			ServerPlaced->CreateComponentNative<verse::replication_component>();
			ServerPlaced->CreateComponentNative<verse::transform_component>();
			ServerPlacedProbe = NewObject<verse::predicts_object_var_probe>(ServerPlaced, SpawnedProbeName);
			ServerPlacedProbe->bSubscribeOnBegin = false;
			bServerProbeAdded = ServerPlaced->AddComponentsNative({ ServerPlacedProbe });
			ServerReferenced->AddEntitiesNative({ ServerPlaced });
		}
		ServerPlacedKept.Reset(ServerPlaced);
		if (!TestTrue(TEXT("the server added the spawned probe to the spawned entity"), bServerProbeAdded))
		{
			return false;
		}
		if (!TestTrue(TEXT("the server's spawned entity and its probe have no name stable for networking"), !ServerPlaced->IsNameStableForNetworking() && !ServerPlacedProbe->IsNameStableForNetworking()))
		{
			return false;
		}

		const bool bCopied = TickUntilWithin([this]()
		{
			if (!Fixture.TestWorld->IsServerObjectReplicated(ServerPlaced) || !Fixture.TestWorld->IsServerObjectReplicated(ServerPlacedProbe))
			{
				return false;
			}
			ClientPlaced = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerPlaced, Fixture.ClientId);
			ClientPlacedProbe = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerPlacedProbe, Fixture.ClientId);
			return ClientPlaced != nullptr && ClientPlaced->IsInScene() && ClientPlacedProbe != nullptr && ClientPlacedProbe->IsInEntity();
		}, MaxSetupSeconds);
		/** Replication destroys these copies once the server moves the entity: a test still reads what they counted. */
		ClientPlacedKept.Reset(ClientPlaced);
		ClientPlacedProbeKept.Reset(ClientPlacedProbe);
		return TestTrue(FString::Printf(TEXT("the client holds copies of the server's spawned entity, in the scene, and of its probe within %.0f s"), MaxSetupSeconds), bCopied);
	}

	/**
	 * The server brings the placed entity under its grandparent, or a spawned one back under the parent it had: removed first and left out of the scene
	 * for OutOfSceneSeconds, removed and added back in the same frame, or in one call while it is in the scene. Under its grandparent a level's entity
	 * becomes a spawned one to replication, and a spawned one replicates anew under either parent: the client is given new copies of the entity and of
	 * its probe, and of its child and the child's probe when it has one, and what the client held before stays out of the scene.
	 * False, the error added, when a part did not come about.
	 */
	bool MovePlacedEntity(EMove Move)
	{
		UWorld* ServerWorld = Fixture.ServerContext.World;
		if (Move != EMove::Direct)
		{
			{
				UE::Cadence::Tests::FScopedGWorld ServerGWorld(ServerWorld);
				ServerPlaced->RemoveFromParentNative();
			}
			if (Move != EMove::RemoveAndAddBack)
			{
				const bool bLeftTheScene = TickUntilWithin([this]() { return !ClientPlaced->IsInScene(); }, MaxSetupSeconds);
				if (!TestTrue(FString::Printf(TEXT("the client's instance of the placed entity left the scene within %.0f s of the server removing the entity"), MaxSetupSeconds), bLeftTheScene))
				{
					return false;
				}
				TickForSecondsNudgingServer(OutOfSceneSeconds);
			}
		}

		const bool bBackUnderItsParent = Move == EMove::RemoveThenAddBack || Move == EMove::RemoveAndAddBack;
		verse::entity* NewParent = bBackUnderItsParent ? ServerReferenced : ASimulationEntity::GetSimulationEntity(ServerWorld, ServerWorld->PersistentLevel);
		if (!TestNotNull(TEXT("the entity the server brings the placed entity under"), NewParent))
		{
			return false;
		}
		{
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(ServerWorld);
			NewParent->AddEntitiesNative({ ServerPlaced });
		}
		const bool bHasChild = ServerChild != nullptr && ServerChildProbe != nullptr;
		bool bChildNameStable = false;
		if (ServerChild != nullptr && ServerChildProbe != nullptr)
		{
			bChildNameStable = ServerChild->IsNameStableForNetworking() || ServerChildProbe->IsNameStableForNetworking();
		}
		if (!TestTrue(TEXT("the name of the server's entity and of its probe is not stable for networking once the server moved the entity, nor is that of its child and of the child's probe"),
			!ServerPlaced->IsNameStableForNetworking() && !ServerPlacedProbe->IsNameStableForNetworking() && !bChildNameStable))
		{
			return false;
		}
		/** Until its new copy reaches the client, the server's entity may still resolve to what the client held before: the wait is for other objects. */
		const bool bReturned = TickUntilWithin([this]()
		{
			if (!Fixture.TestWorld->IsServerObjectReplicated(ServerPlaced) || !Fixture.TestWorld->IsServerObjectReplicated(ServerPlacedProbe))
			{
				return false;
			}
			ClientReadded = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerPlaced, Fixture.ClientId);
			ClientReaddedProbe = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerPlacedProbe, Fixture.ClientId);
			if (ClientReadded == nullptr || !ClientReadded->IsInScene() || ClientReaddedProbe == nullptr || !ClientReaddedProbe->IsInEntity()
				|| ClientReadded == ClientPlaced || ClientReaddedProbe == ClientPlacedProbe || ClientPlaced->IsInScene())
			{
				return false;
			}
			if (ServerChild == nullptr || ServerChildProbe == nullptr)
			{
				return true;
			}
			if (!Fixture.TestWorld->IsServerObjectReplicated(ServerChild) || !Fixture.TestWorld->IsServerObjectReplicated(ServerChildProbe))
			{
				return false;
			}
			ClientChildReadded = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerChild, Fixture.ClientId);
			ClientChildReaddedProbe = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerChildProbe, Fixture.ClientId);
			return ClientChildReadded != nullptr && ClientChildReadded->IsInScene() && ClientChildReaddedProbe != nullptr && ClientChildReaddedProbe->IsInEntity()
				&& ClientChildReadded != ClientChild && ClientChildReaddedProbe != ClientChildProbe;
		}, MaxSetupSeconds);
		return TestTrue(FString::Printf(TEXT("the client holds new copies of the entity the server moved, in the scene, and of its probe%s, and what it held before is out of the scene, within %.0f s"),
			bHasChild ? TEXT(", of its child and of the child's probe") : TEXT(""), MaxSetupSeconds), bReturned);
	}

	int64 ReadTargetMarker(UWorld* World, verse::predicts_object_var_probe* Probe)
	{
		int64 Value = 0;
		CallOn(World, [Probe, &Value]() { Value = Probe->ReadTargetMarker(verse::FExecutionContext::GetActiveContext()).Get(0); });
		return Value;
	}

	/**
	 * Over ObservationSeconds, the server's runs of a moved probe's handler find the entity it is on in the scene, and every run the client makes of it
	 * executes on the client's current copy of the probe, which Predicts knows, and finds the entity in the scene: none executes on what the client
	 * held of the probe before the move, which Predicts no longer knows.
	 */
	void ExpectClientRunsOnCurrentCopy(const verse::predicts_object_var_probe* Server, const verse::predicts_object_var_probe* ClientFirst, const verse::predicts_object_var_probe* ClientCurrent)
	{
		const int32 ServerInSceneBefore = Server->OwnEntityInSceneRuns;
		const int32 CurrentInSceneBefore = ClientCurrent->OwnEntityInSceneRuns;
		const int32 CurrentOutOfSceneBefore = ClientCurrent->OwnEntityOutOfSceneRuns;
		const int32 FirstInSceneBefore = ClientFirst->OwnEntityInSceneRuns;
		const int32 FirstOutOfSceneBefore = ClientFirst->OwnEntityOutOfSceneRuns;
		TickForSecondsNudgingServer(ObservationSeconds);
		const int32 ServerInScene = Server->OwnEntityInSceneRuns - ServerInSceneBefore;
		const int32 CurrentInScene = ClientCurrent->OwnEntityInSceneRuns - CurrentInSceneBefore;
		const int32 CurrentOutOfScene = ClientCurrent->OwnEntityOutOfSceneRuns - CurrentOutOfSceneBefore;
		const int32 FirstInScene = ClientFirst->OwnEntityInSceneRuns - FirstInSceneBefore;
		const int32 FirstOutOfScene = ClientFirst->OwnEntityOutOfSceneRuns - FirstOutOfSceneBefore;
		const bool bCurrentKnown = VersePredicts().IsClientObject(ClientCurrent);
		const bool bFirstKnown = VersePredicts().IsClientObject(ClientFirst);

		TestTrue(FString::Printf(TEXT("the server's runs find the entity it moved in the scene: %d runs over %.1f s"), ServerInScene, ObservationSeconds), ServerInScene > 0);
		TestTrue(FString::Printf(TEXT("the client's runs execute on its current copy of the probe: %d runs on the current copy, %s to Predicts, and %d on what it held before, %s to Predicts, over %.1f s"),
			CurrentInScene + CurrentOutOfScene, bCurrentKnown ? TEXT("known") : TEXT("unknown"),
			FirstInScene + FirstOutOfScene, bFirstKnown ? TEXT("known") : TEXT("unknown"), ObservationSeconds),
			CurrentInScene + CurrentOutOfScene > 0 && FirstInScene + FirstOutOfScene == 0);
		TestEqual(FString::Printf(TEXT("the client's runs that found the moved entity out of the scene over %.1f s"), ObservationSeconds), CurrentOutOfScene + FirstOutOfScene, 0);
		TestTrue(TEXT("the client's current copy of the probe is an object of Predicts"), bCurrentKnown);
		TestFalse(TEXT("what the client held of the probe before the move is still an object of Predicts"), bFirstKnown);
	}

	/**
	 * The placed probe subscribes its handler when its simulation begins again, after cancelling it when its simulation ended or on top of the
	 * subscription it kept. Once the server moved the entity, the client's runs execute on its current copy of the probe, and find the entity in
	 * the scene. That holds for a level's entity and for a spawned one brought under another parent, removed first or moved in one call, and for
	 * a spawned one brought back under the parent it had.
	 */
	void TestTickPassesIsInSceneAfterMove(ETickOnEnd TickOnEnd, EMove Move, EPlacedAs PlacedAs)
	{
		if (!(PlacedAs == EPlacedAs::LevelEntity ? PlaceEntityWithProbe() : SpawnEntityWithProbe()))
		{
			return;
		}

		ServerPlacedProbe->bSubscribeOnBegin = true;
		ServerPlacedProbe->bCancelOnEnd = TickOnEnd == ETickOnEnd::Cancel;
		CallOn(Fixture.ServerContext.World, [this]()
		{
			/** Every run changes a <predicts> var from here on, as a handler that counts its runs does, so payloads keep arriving for the probe. */
			ServerPlacedProbe->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), true);
			ServerPlacedProbe->SubscribeTick(verse::FExecutionContext::GetActiveContext());
		});
		const bool bClientRuns = TickUntilWithin([this]() { return ClientPlacedProbe->OwnEntityInSceneRuns > 0; }, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("the client's runs execute on what it holds of the placed probe and find its entity in the scene within %.0f s of the first subscription: %d server runs, the client's probe %s to Predicts"),
			MaxSetupSeconds, ServerPlacedProbe->OwnEntityInSceneRuns, VersePredicts().IsClientObject(ClientPlacedProbe) ? TEXT("known") : TEXT("unknown")), bClientRuns))
		{
			return;
		}

		if (!MovePlacedEntity(Move))
		{
			return;
		}

		ExpectClientRunsOnCurrentCopy(ServerPlacedProbe, ClientPlacedProbe, ClientReaddedProbe);
	}

	/**
	 * A child entity placed under the placed entity carries a probe of its own, whose handler is the one subscribed. Once the server added the placed
	 * entity back under another parent, the client's runs execute on its current copy of the child's probe, and find the child in the scene.
	 */
	void TestChildTickPassesIsInSceneAfterReadd()
	{
		if (!PlaceEntityWithProbe(/*bWithChild*/ true))
		{
			return;
		}

		ServerChildProbe->bSubscribeOnBegin = true;
		CallOn(Fixture.ServerContext.World, [this]()
		{
			ServerChildProbe->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), true);
			ServerChildProbe->SubscribeTick(verse::FExecutionContext::GetActiveContext());
		});
		const bool bClientRuns = TickUntilWithin([this]() { return ClientChildProbe->OwnEntityInSceneRuns > 0; }, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("the client's runs execute on its own instance of the child's probe and find the child in the scene within %.0f s of the first subscription: %d server runs, the client's instance %s to Predicts"),
			MaxSetupSeconds, ServerChildProbe->OwnEntityInSceneRuns, VersePredicts().IsClientObject(ClientChildProbe) ? TEXT("known") : TEXT("unknown")), bClientRuns))
		{
			return;
		}

		if (!MovePlacedEntity(EMove::RemoveThenAdd))
		{
			return;
		}

		ExpectClientRunsOnCurrentCopy(ServerChildProbe, ClientChildProbe, ClientChildReaddedProbe);
	}

	/**
	 * The placed probe keeps the object its Target var references when its simulation begins again: a plain Verse object, which is neither an entity
	 * nor a component, and which Verse code created outside the entity. Once the server added the entity back under another parent, the Target of the
	 * client's current copy of the probe references an object that carries what the server's carries.
	 */
	void TestKeptObjectFollowsAfterReadd()
	{
		if (!PlaceEntityWithProbe())
		{
			return;
		}

		static constexpr int64 Marker = 7;
		ServerPlacedProbe->bSubscribeOnBegin = true;
		ServerPlacedProbe->bResetTargetsOnBegin = false;
		CallOn(Fixture.ServerContext.World, [this]()
		{
			ServerPlacedProbe->PointTargetAtMarked(verse::FExecutionContext::GetActiveContext(), Marker);
			ServerPlacedProbe->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), true);
			ServerPlacedProbe->SubscribeTick(verse::FExecutionContext::GetActiveContext());
		});
		const bool bFirstInstanceFollows = TickUntilWithin([this]() { return ReadTargetMarker(Fixture.ClientContext.World, ClientPlacedProbe) == Marker; }, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("the Target of the client's own instance of the probe references an object that carries the server's marker within %.0f s of the first subscription: it carries %lld, the server's %lld"),
			MaxSetupSeconds, ReadTargetMarker(Fixture.ClientContext.World, ClientPlacedProbe), Marker), bFirstInstanceFollows))
		{
			return;
		}
		const UObject* ServerTargetBefore = ReadReference(ServerPlacedProbe, "Target");

		if (!MovePlacedEntity(EMove::RemoveThenAdd))
		{
			return;
		}

		TestTrue(TEXT("the server's probe kept the object its Target referenced before the entity left the scene"), ServerTargetBefore != nullptr && ReadReference(ServerPlacedProbe, "Target") == ServerTargetBefore);
		const bool bCurrentCopyFollows = TickUntilWithin([this]() { return ReadTargetMarker(Fixture.ClientContext.World, ClientReaddedProbe) == Marker; }, MaxSetupSeconds);
		TestTrue(FString::Printf(TEXT("the Target of the client's current copy of the probe references an object that carries the server's marker within %.0f s of the client holding the copy: it carries %lld, the server's %lld"),
			MaxSetupSeconds, ReadTargetMarker(Fixture.ClientContext.World, ClientReaddedProbe), Marker), bCurrentCopyFollows);
	}

	int64 ReadSubObjectMarker(UWorld* World, verse::predicts_object_var_probe* Probe)
	{
		int64 Value = 0;
		CallOn(World, [Probe, &Value]() { Value = Probe->ReadSubObjectMarker(verse::FExecutionContext::GetActiveContext()).Get(0); });
		return Value;
	}

	/**
	 * The placed probe owns an object that is neither an entity nor a component: native code creates it with the probe as its outer, so it is among
	 * what a change of parent unregisters under the entity, and registers it with the entity's replication as a subobject of the probe. The probe
	 * keeps a reference to it in a <predicts> var, which is what registers it again. Once the server added the entity back under another parent,
	 * that var of the client's current copy of the probe references an object that carries what the server's carries.
	 */
	void TestOwnedSubObjectFollowsAfterReadd()
	{
		if (!PlaceEntityWithProbe())
		{
			return;
		}

		static constexpr int64 Marker = 9;
		verse::predicts_object_var_subobject* ServerSubObject = nullptr;
		bool bReplicationTookIt = false;
		{
			UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
			ServerSubObject = NewObject<verse::predicts_object_var_subobject>(ServerPlacedProbe);
			bReplicationTookIt = UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(ServerPlacedProbe, ServerSubObject);
		}
		if (!TestTrue(TEXT("the server's object is under the placed entity, and the entity's replication took it as a subobject of the placed probe"), ServerSubObject->IsIn(ServerPlaced) && bReplicationTookIt))
		{
			return;
		}

		ServerPlacedProbe->bSubscribeOnBegin = true;
		CallOn(Fixture.ServerContext.World, [this, ServerSubObject]()
		{
			ServerSubObject->SetMarker(verse::FExecutionContext::GetActiveContext(), Marker);
			ServerPlacedProbe->SetSubObject(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::predicts_object_var_subobject>(ServerSubObject));
			ServerPlacedProbe->SetHeartbeatOn(verse::FExecutionContext::GetActiveContext(), true);
			ServerPlacedProbe->SubscribeTick(verse::FExecutionContext::GetActiveContext());
		});
		const bool bFirstInstanceFollows = TickUntilWithin([this]() { return ReadSubObjectMarker(Fixture.ClientContext.World, ClientPlacedProbe) == Marker; }, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("the SubObject of the client's own instance of the probe references an object that carries the server's marker within %.0f s of the first subscription: it carries %lld, the server's %lld"),
			MaxSetupSeconds, ReadSubObjectMarker(Fixture.ClientContext.World, ClientPlacedProbe), Marker), bFirstInstanceFollows))
		{
			return;
		}

		if (!MovePlacedEntity(EMove::RemoveThenAdd))
		{
			return;
		}

		TestTrue(TEXT("the server's object is still under the entity the server added back, and its name is not stable for networking"), ServerSubObject->IsIn(ServerPlaced) && !ServerSubObject->IsNameStableForNetworking());
		const bool bCurrentCopyFollows = TickUntilWithin([this]() { return ReadSubObjectMarker(Fixture.ClientContext.World, ClientReaddedProbe) == Marker; }, MaxSetupSeconds);
		TestTrue(FString::Printf(TEXT("the SubObject of the client's current copy of the probe references an object that carries the server's marker within %.0f s of the client holding the copy: it carries %lld, the server's %lld"),
			MaxSetupSeconds, ReadSubObjectMarker(Fixture.ClientContext.World, ClientReaddedProbe), Marker), bCurrentCopyFollows);
	}

	/**
	 * The handler of a probe on another entity keeps a reference to the placed entity in a <predicts> var. Once the server added the entity back under
	 * another parent, the client's runs ask its current copy of the entity, and find it in the scene.
	 */
	void TestReferencePassesIsInSceneAfterReadd()
	{
		if (!PlaceEntityWithProbe())
		{
			return;
		}

		CallOn(Fixture.ServerContext.World, [this]() { ServerProbe->SetEntityTarget(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerPlaced)); });
		const bool bAsksOwnInstance = TickUntilWithin([this]() { return ClientProbe->LastEntityAsked.Get() == ClientPlaced; }, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("the client's runs ask its own instance of the placed entity within %.0f s of the server pointing the probe at the entity"), MaxSetupSeconds), bAsksOwnInstance))
		{
			return;
		}

		if (!MovePlacedEntity(EMove::RemoveThenAdd))
		{
			return;
		}

		const bool bAsksCurrentCopy = TickUntilWithin([this]() { return ClientProbe->LastEntityAsked.Get() == ClientReadded; }, MaxSetupSeconds);
		if (!TestTrue(FString::Printf(TEXT("the client's runs ask its current copy of the entity within %.0f s of the client holding it: the newest run asked %s"), MaxSetupSeconds,
			bAsksCurrentCopy ? TEXT("the current copy") : ClientProbe->LastEntityAsked.Get() == ClientPlaced ? TEXT("the client's own instance, out of the scene") : TEXT("neither of the two")), bAsksCurrentCopy))
		{
			return;
		}
		const int32 InSceneBefore = ClientProbe->EntityInSceneRuns;
		const int32 OutOfSceneBefore = ClientProbe->EntityOutOfSceneRuns;
		TickForSecondsNudgingServer(ObservationSeconds);
		const int32 InScene = ClientProbe->EntityInSceneRuns - InSceneBefore;
		TestTrue(FString::Printf(TEXT("the client's runs find the entity the server added back in the scene: %d runs over %.1f s"), InScene, ObservationSeconds), InScene > 0);
		TestEqual(FString::Printf(TEXT("the client's runs that found the referenced entity out of the scene over %.1f s"), ObservationSeconds), ClientProbe->EntityOutOfSceneRuns - OutOfSceneBefore, 0);
		TestTrue(TEXT("the client's runs still ask its current copy of the entity"), ClientProbe->LastEntityAsked.Get() == ClientReadded);
	}

END_DEFINE_CADENCE_SPEC(FPredictsEntityInSceneTest)

void FPredictsEntityInSceneTest::Define()
{
	AfterEach([this]()
	{
		ServerReferenced = nullptr;
		ClientReferenced = nullptr;
		ForgetPlacedEntity();
		TearDownWorlds();
	});

	DefineForEachCadenceMode([this]()
	{
		/** The server removes the entity from its parent and keeps the reference, as a handler does that still holds the entity it followed. */
		It("removed entity fails IsInScene", [this]()
		{
			/** In the scene: the check holds on both sides, and the client's runs ask the client's own instance. */
			const bool bFoundInScene = TickUntilWithin([this]() { return ServerProbe->EntityInSceneRuns > 0 && ClientProbe->EntityInSceneRuns > 0; }, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("the runs of both sides find the entity in the scene within %.0f s of the server pointing the probe at it: %d server runs, %d client runs"),
				MaxSetupSeconds, ServerProbe->EntityInSceneRuns, ClientProbe->EntityInSceneRuns), bFoundInScene))
			{
				return;
			}
			if (!TestTrue(TEXT("the client's runs ask the client's own instance of the entity"), ClientProbe->LastEntityAsked.Get() == ClientReferenced))
			{
				return;
			}

			{
				UE::Cadence::Tests::FScopedGWorld ServerGWorld(Fixture.ServerContext.World);
				ServerReferenced->RemoveFromParentNative();
			}
			/** The server's entity is out of the scene from here on: every server run since the removal is judged. */
			const int32 ServerInSceneBefore = ServerProbe->EntityInSceneRuns;
			const int32 ServerOutOfSceneBefore = ServerProbe->EntityOutOfSceneRuns;
			const bool bLeftTheScene = TickUntilWithin([this]() { return !ClientReferenced->IsInScene(); }, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("the client's instance of the entity left the scene within %.0f s of the server removing the entity"), MaxSetupSeconds), bLeftTheScene))
			{
				return;
			}

			/**
			 * Out of the scene, the server keeps its reference and every server run keeps asking and seeing IsInScene fail.
			 * Because the removed entity is tracked by its Iris handle, retiring that handle tears down its Predicts cell on
			 * the client without clearing the user's EntityTarget var; touching that dead reference aborts the client's
			 * <predicts> handler silently, so no client run (forward or replayed) observes the removed entity in the scene.
			 */
			const bool bCellRetiredOnClient = TickUntilWithin([this]()
			{
				return !VersePredicts().ObjectIdOf(ServerReferenced).IsValid() && !VersePredicts().IsClientObject(ClientReferenced);
			}, MaxSetupSeconds);
			if (!TestTrue(FString::Printf(TEXT("the removed entity's Predicts cell retires on server and client within %.0f s"), MaxSetupSeconds), bCellRetiredOnClient))
			{
				return;
			}

			const int32 ClientInSceneBefore = ClientProbe->EntityInSceneRuns;
			const int32 ClientOutOfSceneBefore = ClientProbe->EntityOutOfSceneRuns;
			const int32 ClientOwnBefore = ClientProbe->OwnEntityInSceneRuns;
			TickForSecondsNudgingServer(ObservationSeconds);
			const int32 ServerOutOfScene = ServerProbe->EntityOutOfSceneRuns - ServerOutOfSceneBefore;
			const int32 ClientOutOfScene = ClientProbe->EntityOutOfSceneRuns - ClientOutOfSceneBefore;
			const int32 ClientOwnInScene = ClientProbe->OwnEntityInSceneRuns - ClientOwnBefore;
			TestTrue(TEXT("the client's instance of the entity is still a valid object, out of the scene"), IsValid(ClientReferenced) && !ClientReferenced->IsInScene());
			TestTrue(FString::Printf(TEXT("the server went on asking with the reference kept: %d server runs since the removal"), ServerOutOfScene), ServerOutOfScene > 0);
			TestEqual(FString::Printf(TEXT("the client's handler aborts silently on the dead reference over %.1f s (own runs)"), ObservationSeconds), ClientOwnInScene, 0);
			TestEqual(FString::Printf(TEXT("the client's handler aborts silently on the dead reference over %.1f s (out-of-scene runs)"), ObservationSeconds), ClientOutOfScene, 0);
			TestEqual(TEXT("the server's runs that found the removed entity in the scene since the removal"), ServerProbe->EntityInSceneRuns - ServerInSceneBefore, 0);
			TestEqual(FString::Printf(TEXT("the client's runs, forward or replayed, that found its instance of the removed entity in the scene over %.1f s"), ObservationSeconds), ClientProbe->EntityInSceneRuns - ClientInSceneBefore, 0);
		});

		/** The probe cancels its handler when its entity leaves the scene, and subscribes it again when the entity comes back. */
		It("resubscribed tick passes IsInScene after re-add", [this]()
		{
			TestTickPassesIsInSceneAfterMove(ETickOnEnd::Cancel, EMove::RemoveThenAdd, EPlacedAs::LevelEntity);
		});

		/** The probe keeps the subscription it has when its entity leaves the scene, and makes another when the entity comes back. */
		It("kept tick passes IsInScene after re-add", [this]()
		{
			TestTickPassesIsInSceneAfterMove(ETickOnEnd::Keep, EMove::RemoveThenAdd, EPlacedAs::LevelEntity);
		});

		/** The server adds the entity under another parent while it is in the scene: the removal and the return are one call, in one frame. */
		It("tick passes IsInScene after direct move", [this]()
		{
			TestTickPassesIsInSceneAfterMove(ETickOnEnd::Cancel, EMove::Direct, EPlacedAs::LevelEntity);
		});

		/** A spawned entity, which Predicts already tells by its Iris handle: the handle ends while the entity is out of the scene, and it returns under another. */
		It("spawned tick passes IsInScene after re-add", [this]()
		{
			TestTickPassesIsInSceneAfterMove(ETickOnEnd::Cancel, EMove::RemoveThenAdd, EPlacedAs::Spawned);
		});

		/** A spawned entity moved in one call: Predicts still holds the handle that ended when the server's replication gives the entity another. */
		It("spawned tick passes IsInScene after direct move", [this]()
		{
			TestTickPassesIsInSceneAfterMove(ETickOnEnd::Cancel, EMove::Direct, EPlacedAs::Spawned);
		});

		/** A spawned entity that comes back under the parent it had keeps its outer: only its Iris handles, the one that ended and the one it returns under, tell Predicts. */
		It("spawned tick passes IsInScene after same-parent re-add", [this]()
		{
			TestTickPassesIsInSceneAfterMove(ETickOnEnd::Cancel, EMove::RemoveThenAddBack, EPlacedAs::Spawned);
		});

		/** The same, the probe keeping the subscription it has while its entity is out of the scene. */
		It("kept spawned tick passes IsInScene after same-parent re-add", [this]()
		{
			TestTickPassesIsInSceneAfterMove(ETickOnEnd::Keep, EMove::RemoveThenAddBack, EPlacedAs::Spawned);
		});

		/** A spawned entity removed and added back in one frame: its handle ends and it has another before Predicts replicates again. */
		It("spawned tick passes IsInScene after same-frame re-add", [this]()
		{
			TestTickPassesIsInSceneAfterMove(ETickOnEnd::Cancel, EMove::RemoveAndAddBack, EPlacedAs::Spawned);
		});

		/** The probe is on a child of the entity the server removes and adds back: the child changes parent with it. */
		It("child tick passes IsInScene after re-add", [this]()
		{
			TestChildTickPassesIsInSceneAfterReadd();
		});

		/** The handler of a probe on another entity keeps a reference to the entity that leaves the scene and comes back. */
		It("referenced entity passes IsInScene after re-add", [this]()
		{
			TestReferencePassesIsInSceneAfterReadd();
		});

		/** The probe keeps an object that is neither an entity nor a component across the removal and the return. */
		It("kept object follows the entity after re-add", [this]()
		{
			TestKeptObjectFollowsAfterReadd();
		});

		/** The probe owns an object under the entity that is neither an entity nor a component, and that replicates as a subobject of the probe. */
		It("owned subobject follows the entity after re-add", [this]()
		{
			TestOwnedSubObjectFollowsAfterReadd();
		});
	});
}

} // namespace CadenceSceneGraphTests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
