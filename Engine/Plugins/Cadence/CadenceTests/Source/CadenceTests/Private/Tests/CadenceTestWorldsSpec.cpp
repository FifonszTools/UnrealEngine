// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceTestWorlds.h"

#include "Cadence/CadenceSubsystem.h"
#include "Engine/Engine.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Tests/NetTestHelpers.h"
#include "Tickable.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::FixtureSpec
{
	static int32 GetIntCVar(const TCHAR* Name)
	{
		const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
		return CVar ? CVar->GetInt() : INDEX_NONE;
	}

	static float GetFloatCVar(const TCHAR* Name)
	{
		const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
		return CVar ? CVar->GetFloat() : -1.0f;
	}

	/** Whether the environment names one of the passes ApplyCadenceCVars sets after the profile. */
	static bool HasEnvironmentPass()
	{
		for (const TCHAR* Name : { TEXT("CADENCE_TEST_CVARS"), TEXT("CADENCE_COALESCE_PASS"), TEXT("CADENCE_RESIMSPREAD_PASS") })
		{
			if (!FPlatformMisc::GetEnvironmentVariable(Name).IsEmpty())
			{
				return true;
			}
		}
		return false;
	}

	/** A global system not attached to any world, as the engine loop ticks once per frame. */
	class FCountingTickable : public FTickableGameObject
	{
	public:
		int32 NumTicks = 0;

		virtual void Tick(float DeltaTime) override
		{
			++NumTicks;
		}
		virtual ETickableTickType GetTickableTickType() const override
		{
			return ETickableTickType::Always;
		}
		virtual TStatId GetStatId() const override
		{
			RETURN_QUICK_DECLARE_CYCLE_STAT(FCountingTickable, STATGROUP_Tickables);
		}
	};
}

/** The Cadence client/server fixture itself: worlds under Cadence, ticking, and that every cvar it set comes back. */
BEGIN_DEFINE_CADENCE_SPEC(FCadenceTestWorldsSpec, UE::Cadence::Tests::FSpecBase, "Cadence.Tests.Fixture", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_CADENCE_SPEC(FCadenceTestWorldsSpec)

void FCadenceTestWorldsSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::FixtureSpec;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	DefineForEachCadenceMode([this]()
	{
		It("engages Cadence on the server and the client", [this]()
		{
			if (!Fixture.SetUp(*this, FixtureOptions()))
			{
				return;
			}
			const bool bEngaged = Fixture.TickUntilEngaged(300);
			TestTrue(TEXT("Cadence is active on the server and the client within 300 ticks"), bEngaged);
			const bool bVariableFrame = (CadenceMode == ECadenceMode::VariableTick);
			TestTrue(*FString::Printf(TEXT("The server runs %s"), LexToString(CadenceMode)), UCadenceSubsystem::IsVariableFrame(Fixture.ServerContext.World) == bVariableFrame);
			TestTrue(*FString::Printf(TEXT("The client runs %s"), LexToString(CadenceMode)), UCadenceSubsystem::IsVariableFrame(Fixture.ClientContext.World) == bVariableFrame);
		});

		It("follows a client that leaves its world when it loses its connection", [this]()
		{
			AddExpectedError(TEXT("closed by the spec"), EAutomationExpectedErrorFlags::Contains, 0);
			/** Under this block mode the fixture waits for each client world's solver after the client's tick, which reads that world. */
			Fixture.CVars.SetInt(TEXT("p.AsyncPhysicsBlockMode"), 2);
			if (!Fixture.SetUp(*this, FixtureOptions()) || !TestTrue(TEXT("Cadence engaged on both sides"), Fixture.TickUntilEngaged()))
			{
				return;
			}
			const TWeakObjectPtr<UWorld> FirstClientWorld(Fixture.ClientContext.World);
			/** What the client's net driver reports when the server has closed the connection. */
			GEngine->BroadcastNetworkFailure(Fixture.ClientContext.World, Fixture.ClientContext.NetDriver, ENetworkFailure::ConnectionLost, TEXT("closed by the spec"));
			const bool bLeft = Fixture.TickUntil([FirstClientWorld]() { return !FirstClientWorld.IsValid(); }, 300);
			if (!TestTrue(TEXT("the client left its world after it lost its connection"), bLeft))
			{
				return;
			}
			Fixture.Tick(3);
			TestTrue(TEXT("the fixture's client context is the world the client is in now"), Fixture.ClientContext.World == Fixture.TestWorld->Clients[Fixture.ClientId].GetWorld());
		});

		It("restores cvars after teardown", [this]()
		{
			const int32 FrameModel = GetIntCVar(TEXT("cadence.FrameModel"));
			const int32 ResimAlways = GetIntCVar(TEXT("cadence.VariableFrame.ResimAlways"));
			const int32 Enable = GetIntCVar(TEXT("cadence.Enable"));
			Fixture.SetUp(*this, FixtureOptions());
			TestEqual(TEXT("cadence.FrameModel is the mode's during the spec"), GetIntCVar(TEXT("cadence.FrameModel")), (CadenceMode == ECadenceMode::VariableTick) ? 1 : 0);
			Fixture.TearDown();
			TestEqual(TEXT("cadence.FrameModel restored"), GetIntCVar(TEXT("cadence.FrameModel")), FrameModel);
			TestEqual(TEXT("cadence.VariableFrame.ResimAlways restored"), GetIntCVar(TEXT("cadence.VariableFrame.ResimAlways")), ResimAlways);
			TestEqual(TEXT("cadence.Enable restored"), GetIntCVar(TEXT("cadence.Enable")), Enable);
		});

		// A setup that stops after the cvars, before any world exists (a failed browse can't stand in: FTestWorlds left behind by a server that
		// failed to load its map breaks the client's static actors in the specs after it).
		It("restores cvars when setup stopped before the worlds", [this]()
		{
			const int32 FrameModel = GetIntCVar(TEXT("cadence.FrameModel"));
			ApplyCadenceCVars(Fixture.CVars, CadenceMode);
			TestEqual(TEXT("cadence.FrameModel is the mode's after the cvars"), GetIntCVar(TEXT("cadence.FrameModel")), (CadenceMode == ECadenceMode::VariableTick) ? 1 : 0);
			Fixture.TearDown();
			TestEqual(TEXT("cadence.FrameModel restored"), GetIntCVar(TEXT("cadence.FrameModel")), FrameModel);
		});

		It("the AsConfigured profile turns Cadence on and leaves coalescing, ResimSpread, the frame budget and the input subscription filter as they were", [this]()
		{
			for (const TCHAR* Name : { TEXT("cadence.Enable"), TEXT("cadence.FrameModel"), TEXT("cadence.CoupledPhysics"), TEXT("cadence.ClientPrediction"), TEXT("cadence.Resim.Coalescing.Enable"), TEXT("cadence.Resim.ResimSpread.Enable"), TEXT("cadence.Perf.FrameBudgetMs"), TEXT("cadence.Input.FilterBySubscription") })
			{
				if (!TestNotNull(FString::Printf(TEXT("%s exists"), Name), IConsoleManager::Get().FindConsoleVariable(Name)))
				{
					return;
				}
			}
			const int32 Coalescing = GetIntCVar(TEXT("cadence.Resim.Coalescing.Enable"));
			const int32 ResimSpread = GetIntCVar(TEXT("cadence.Resim.ResimSpread.Enable"));
			const float FrameBudgetMs = GetFloatCVar(TEXT("cadence.Perf.FrameBudgetMs"));
			const int32 FilterBySubscription = GetIntCVar(TEXT("cadence.Input.FilterBySubscription"));
			ApplyCadenceCVars(Fixture.CVars, CadenceMode, ECadenceTestProfile::AsConfigured);
			TestEqual(TEXT("cadence.Enable is on under the AsConfigured profile"), GetIntCVar(TEXT("cadence.Enable")), 1);
			TestEqual(TEXT("cadence.FrameModel is the mode's under the AsConfigured profile"), GetIntCVar(TEXT("cadence.FrameModel")), (CadenceMode == ECadenceMode::VariableTick) ? 1 : 0);
			/** A pass named in the environment sets cvars after the profile, the coupling, client prediction and the four below among them, so those are only checked without one. */
			if (!HasEnvironmentPass())
			{
				TestEqual(TEXT("cadence.CoupledPhysics is on under Fixed Tick alone"), GetIntCVar(TEXT("cadence.CoupledPhysics")), (CadenceMode == ECadenceMode::FixedTick) ? 1 : 0);
				TestEqual(TEXT("cadence.ClientPrediction is on under the AsConfigured profile"), GetIntCVar(TEXT("cadence.ClientPrediction")), 1);
				TestEqual(TEXT("cadence.Resim.Coalescing.Enable keeps its value"), GetIntCVar(TEXT("cadence.Resim.Coalescing.Enable")), Coalescing);
				TestEqual(TEXT("cadence.Resim.ResimSpread.Enable keeps its value"), GetIntCVar(TEXT("cadence.Resim.ResimSpread.Enable")), ResimSpread);
				TestEqual(TEXT("cadence.Perf.FrameBudgetMs keeps its value"), GetFloatCVar(TEXT("cadence.Perf.FrameBudgetMs")), FrameBudgetMs);
				TestEqual(TEXT("cadence.Input.FilterBySubscription keeps its value"), GetIntCVar(TEXT("cadence.Input.FilterBySubscription")), FilterBySubscription);
			}
		});

		It("nested cvar overrides restore the original", [this]()
		{
			const int32 ResimAlways = GetIntCVar(TEXT("cadence.VariableFrame.ResimAlways"));
			if (!Fixture.SetUp(*this, FixtureOptions()))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.ResimAlways"), 0);
			TestEqual(TEXT("The caller's override wins"), GetIntCVar(TEXT("cadence.VariableFrame.ResimAlways")), 0);
			Fixture.TearDown();
			TestEqual(TEXT("cadence.VariableFrame.ResimAlways back to its value before SetUp"), GetIntCVar(TEXT("cadence.VariableFrame.ResimAlways")), ResimAlways);
		});

		It("ticks the server alone", [this]()
		{
			FFixtureOptions Options = FixtureOptions();
			Options.bConnectClient = false;
			if (!Fixture.SetUp(*this, Options))
			{
				return;
			}
			Fixture.Tick(10);
			const UWorld* ServerWorld = Fixture.ServerContext.World;
			if (ServerWorld == nullptr)
			{
				AddError(TEXT("No server world"));
				return;
			}
			TestTrue(TEXT("The server world advanced"), ServerWorld->GetTimeSeconds() > 0.0);
			TestNull(TEXT("No client world"), Fixture.ClientContext.World);
		});

		It("ticks global systems once per frame", [this]()
		{
			if (!Fixture.SetUp(*this, FixtureOptions()))
			{
				return;
			}
			FCountingTickable Counter;
			Fixture.Tick(1);
			TestEqual(TEXT("Fixture.Tick ticks a global system once"), Counter.NumTicks, 1);
			TickFrame(*Fixture.TestWorld, Fixture.ServerContext.World, Fixture.ClientContext.World, 0, Fixture.TestWorld->GetTickDeltaSeconds());
			TestEqual(TEXT("TickFrame ticks a global system once"), Counter.NumTicks, 2);
		});

		It("broadcasts the global tick delegates once per frame, also when frames nest", [this]()
		{
			if (!Fixture.SetUp(*this, FixtureOptions()))
			{
				return;
			}
			UE::Net::FTestWorlds& TestWorld = *Fixture.TestWorld;
			int32 NumPre = 0;
			int32 NumPost = 0;
			const FDelegateHandle PreHandle = TestWorld.PreGlobalTickDelegate.AddLambda([&NumPre](float) { ++NumPre; });
			const FDelegateHandle PostHandle = TestWorld.PostGlobalTickDelegate.AddLambda([&NumPost](float) { ++NumPost; });
			FCountingTickable Counter;

			Fixture.Tick(1);
			TestEqual(TEXT("One pre-tick broadcast per fixture frame"), NumPre, 1);
			TestEqual(TEXT("One post-tick broadcast per fixture frame"), NumPost, 1);

			const UWorld* ServerWorld = Fixture.ServerContext.World;
			const double ServerTimeBefore = ServerWorld ? ServerWorld->GetTimeSeconds() : 0.0;
			// 0.05 s: at least one sub-tick under Fixed Tick (1/30 s step), where a 16.6 ms frame may run none.
			TestWorld.SetTickInSeconds(0.05f);
			TestWorld.TickGlobalSystems([&TestWorld]()
			{
				TestWorld.TickGlobalSystems([&TestWorld]()
				{
					TestWorld.TickServer();
					TestWorld.TickClients();
				});
			});
			TestEqual(TEXT("A nested frame adds one pre-tick broadcast"), NumPre, 2);
			TestEqual(TEXT("A nested frame adds one post-tick broadcast"), NumPost, 2);
			TestEqual(TEXT("A nested frame ticks a global system once"), Counter.NumTicks, 2);
			TestTrue(TEXT("The nested frame's ticks ran"), ServerWorld != nullptr && ServerWorld->GetTimeSeconds() > ServerTimeBefore);

			TestWorld.PreGlobalTickDelegate.Remove(PreHandle);
			TestWorld.PostGlobalTickDelegate.Remove(PostHandle);
		});

		It("TickFrame advances the worlds by its delta", [this]()
		{
			FFixtureOptions Options = FixtureOptions();
			Options.bConnectClient = false;
			if (!Fixture.SetUp(*this, Options))
			{
				return;
			}
			Fixture.Tick(10);
			const UWorld* ServerWorld = Fixture.ServerContext.World;
			if (ServerWorld == nullptr)
			{
				AddError(TEXT("No server world"));
				return;
			}
			const double Before = ServerWorld->GetTimeSeconds();
			TickFrame(*Fixture.TestWorld, Fixture.ServerContext.World, nullptr, 0, 0.05f);
			const double Advance = ServerWorld->GetTimeSeconds() - Before;
			if (CadenceMode == ECadenceMode::FixedTick)
			{
				// Fixed Tick runs whole steps of cadence.FixedDeltaTime out of the accumulated frame time, so the carry from the earlier frames can add one.
				const IConsoleVariable* StepCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.FixedDeltaTime"));
				if (!TestNotNull(TEXT("cadence.FixedDeltaTime exists"), StepCVar))
				{
					return;
				}
				const double Step = StepCVar->GetFloat();
				const double Steps = Advance / Step;
				TestTrue(TEXT("The server world advanced by whole fixed steps"), FMath::IsNearlyEqual(Steps, FMath::RoundToDouble(Steps), 0.01));
				TestTrue(TEXT("The server world advanced within one fixed step of the frame's delta"), FMath::Abs(Advance - 0.05) < Step + 0.001);
			}
			else
			{
				TestEqual(TEXT("The server world advanced by the frame's delta"), Advance, 0.05, 0.001);
			}
		});
	});

	It("a missing cvar fails the test and creates nothing", [this]()
	{
		AddExpectedMessagePlain(TEXT("FScopedCVars: the console variable cadence.Tests.DoesNotExist"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 2);
		FScopedCVars CVars;
		CVars.SetString(TEXT("cadence.Tests.DoesNotExist"), TEXT("x"));
		CVars.SetInt(TEXT("cadence.Tests.DoesNotExistInt"), 1);
		CVars.RestoreAll();
		TestNull(TEXT("Nothing was created"), IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Tests.DoesNotExist")));
	});

	It("restores a cvar's priority too, so lower-priority settings still apply afterwards", [this]()
	{
		const TCHAR* Name = TEXT("cadence.Tests.PriorityProbe");
		IConsoleVariable* Probe = IConsoleManager::Get().RegisterConsoleVariable(Name, 0, TEXT("Cadence.Tests.Fixture spec probe."), ECVF_Default);
		if (Probe == nullptr)
		{
			AddError(TEXT("Probe cvar registered"));
			return;
		}
		ON_SCOPE_EXIT { IConsoleManager::Get().UnregisterConsoleObject(Name, /*bKeepState*/ false); };
		{
			FScopedCVars CVars;
			CVars.SetInt(Name, 5);
			TestEqual(TEXT("Set"), Probe->GetInt(), 5);
		}
		TestEqual(TEXT("Value restored"), Probe->GetInt(), 0);
		TestEqual(TEXT("Priority restored to the constructor's"), static_cast<uint32>(Probe->GetFlags()) & ECVF_SetByMask, static_cast<uint32>(ECVF_SetByConstructor));
		Probe->Set(7, ECVF_SetByProjectSetting);
		TestEqual(TEXT("A project-setting set afterwards takes effect"), Probe->GetInt(), 7);
	});

	It("keeps a console-priority value set while it was overridden", [this]()
	{
		const TCHAR* Name = TEXT("cadence.Tests.PriorityProbe");
		IConsoleVariable* Probe = IConsoleManager::Get().RegisterConsoleVariable(Name, 0, TEXT("Cadence.Tests.Fixture spec probe."), ECVF_Default);
		if (Probe == nullptr)
		{
			AddError(TEXT("Probe cvar registered"));
			return;
		}
		ON_SCOPE_EXIT { IConsoleManager::Get().UnregisterConsoleObject(Name, /*bKeepState*/ false); };
		{
			FScopedCVars CVars;
			CVars.SetInt(Name, 5);
			// Someone types it into the console while the spec runs.
			Probe->Set(9, ECVF_SetByConsole);
		}
		TestEqual(TEXT("The newer console value stays"), Probe->GetInt(), 9);
	});

	It("restores a string cvar", [this]()
	{
		IConsoleVariable* Cumulative = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.CumulativeActions"));
		if (!Cumulative)
		{
			AddInfo(TEXT("cadence.Input.CumulativeActions doesn't exist in this build; nothing to check"));
			return;
		}
		const FString Before = Cumulative->GetString();
		const uint32 BeforePriority = static_cast<uint32>(Cumulative->GetFlags()) & ECVF_SetByMask;
		{
			FScopedCVars CVars;
			CVars.SetString(TEXT("cadence.Input.CumulativeActions"), TEXT("IA_CadenceTestsLook"));
			TestEqual(TEXT("Set"), Cumulative->GetString(), FString(TEXT("IA_CadenceTestsLook")));
		}
		TestEqual(TEXT("Restored when the scope ends"), Cumulative->GetString(), Before);

		// Code that sets it afterwards at code priority (the testbed's SetCumulativeActions) must still win, unless something above code
		// priority (console, command line) had already set it.
		if (BeforePriority > static_cast<uint32>(ECVF_SetByCode))
		{
			AddInfo(TEXT("cadence.Input.CumulativeActions was set above code priority before the spec; skipping the code-priority check"));
			return;
		}
		Cumulative->Set(TEXT("IA_CadenceTestsAfter"), ECVF_SetByCode);
		TestEqual(TEXT("A code-priority set after the scope takes effect"), Cumulative->GetString(), FString(TEXT("IA_CadenceTestsAfter")));
		// Put it back without leaving it at code priority when it started lower.
		if (BeforePriority < static_cast<uint32>(ECVF_SetByCode))
		{
			Cumulative->Unset(ECVF_SetByCode);
		}
		else
		{
			Cumulative->Set(*Before, ECVF_SetByCode);
		}
		TestEqual(TEXT("Back to its value before the spec"), Cumulative->GetString(), Before);
	});

	It("same seed gives the same frame times and network ticks", [this]()
	{
		FFrameTimes A;
		FFrameTimes B;
		A.Reset(FFrameTimes::EMode::VariableIndependent);
		B.Reset(FFrameTimes::EMode::VariableIndependent);
		bool bAllEqual = true;
		bool bAnySidesDiffer = false;
		for (int32 Index = 0; Index < 100; ++Index)
		{
			const TPair<float, float> TimesA = A.Next();
			const TPair<float, float> TimesB = B.Next();
			bAllEqual &= (TimesA == TimesB);
			bAnySidesDiffer |= (TimesA.Key != TimesA.Value);
		}
		TestTrue(TEXT("Two sequences from the same seeds are equal"), bAllEqual);
		TestTrue(TEXT("Independent mode gives the sides different times"), bAnySidesDiffer);

		A.Reset(FFrameTimes::EMode::VariableJitter);
		B.Reset(FFrameTimes::EMode::VariableJitter);
		bool bNetworkEqual = true;
		bool bAnyBelowLag = false;
		bool bAnyClientBelowLag = false;
		for (int32 Index = 0; Index < 200; ++Index)
		{
			const FFrameTimes::FNetworkTick NetA = A.NextNetwork(4);
			const FFrameTimes::FNetworkTick NetB = B.NextNetwork(4);
			bNetworkEqual &= NetA.ServerDelayFrames == NetB.ServerDelayFrames && NetA.ClientDelayFrames == NetB.ClientDelayFrames
				&& NetA.bServerDrop == NetB.bServerDrop && NetA.bClientDrop == NetB.bClientDrop;
			bAnyBelowLag |= NetA.ServerDelayFrames < 4;
			bAnyClientBelowLag |= NetA.ClientDelayFrames < 4;
			TestTrue(TEXT("Server delay stays within 2 to 4 frames"), NetA.ServerDelayFrames >= 2 && NetA.ServerDelayFrames <= 4);
			TestTrue(TEXT("Client delay stays within 2 to 4 frames"), NetA.ClientDelayFrames >= 2 && NetA.ClientDelayFrames <= 4);
		}
		TestTrue(TEXT("Two network sequences from the same seed are equal"), bNetworkEqual);
		TestTrue(TEXT("Jitter varies the server delay"), bAnyBelowLag);
		TestTrue(TEXT("Jitter varies the client delay"), bAnyClientBelowLag);
	});

	It("jitter holds back at least half an odd lag", [this]()
	{
		FFrameTimes Times;
		Times.Reset(FFrameTimes::EMode::VariableJitter);
		uint32 MinDelay = TNumericLimits<uint32>::Max();
		for (int32 Index = 0; Index < 200; ++Index)
		{
			const FFrameTimes::FNetworkTick Net = Times.NextNetwork(3);
			MinDelay = FMath::Min(MinDelay, FMath::Min(Net.ServerDelayFrames, Net.ClientDelayFrames));
		}
		TestEqual(TEXT("The shortest delay for a lag of 3 is 2 frames"), MinDelay, 2u);
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
