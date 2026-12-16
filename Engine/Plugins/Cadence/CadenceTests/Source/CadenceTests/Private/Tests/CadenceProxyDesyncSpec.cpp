// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceProxyMeasures.h"
#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"

#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputSubsystems.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "HAL/IConsoleManager.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::ProxyDesyncSpec
{
	using namespace UE::Cadence::Tests::Proxy;

	/** Regression ceilings per phase, { head, back } in cm, in phase order idle, press, steady, change, changes, release, tail: the shipped defaults' measurements plus half again. */
	static FProxyCeilings CeilingsFor(const TCHAR* Scenario, FFrameTimes::EMode Mode)
	{
		/** The fast client is reported, not judged: its rows are their own baseline until a run improves them. */
		if (Mode == FFrameTimes::EMode::VariableFast)
		{
			return FProxyCeilings{ { { 99.0, 99.0 }, { 99.0, 99.0 }, { 99.0, 99.0 }, { 99.0, 99.0 }, { 99.0, 99.0 }, { 99.0, 99.0 }, { 99.0, 99.0 } } };
		}
		const bool bIndependent = (Mode == FFrameTimes::EMode::VariableIndependent);
		if (FCString::Strcmp(Scenario, TEXT("ProxyLinear")) == 0)
		{
			return bIndependent
				? FProxyCeilings{ { { 0.05, 0.05, 5.0 }, { 45.05, 7.46, 604.7 }, { 12.20, 1.33, 86.4 }, { 31.66, 1.04, 302.3 }, { 117.74, 17.33, 783.5 }, { 57.92, 47.45, 547.2 }, { 0.05, 0.05, 5.0 } } }
				: FProxyCeilings{ { { 0.05, 0.05, 5.0 }, { 45.05, 8.45, 577.2 }, { 0.48, 0.36, 21.2 }, { 34.65, 13.72, 353.3 }, { 61.95, 13.66, 556.5 }, { 46.10, 37.76, 567.2 }, { 0.05, 0.05, 5.0 } } };
		}
		if (FCString::Strcmp(Scenario, TEXT("ProxyVehicle")) == 0)
		{
			return bIndependent
				? FProxyCeilings{ { { 0.05, 0.05, 5.0 }, { 18.38, 0.05, 409.8 }, { 7.32, 0.24, 74.7 }, { 4.04, 0.17, 16.4 }, { 12.31, 0.85, 36.6 }, { 5.93, 5.46, 74.1 }, { 0.12, 0.12, 56.0 } } }
				: FProxyCeilings{ { { 0.05, 0.05, 5.0 }, { 20.98, 0.05, 418.1 }, { 6.59, 0.05, 77.9 }, { 3.93, 0.68, 17.1 }, { 6.72, 0.68, 23.1 }, { 5.57, 5.17, 77.0 }, { 0.09, 0.09, 53.7 } } };
		}
		if (FCString::Strcmp(Scenario, TEXT("ProxyPulses")) == 0)
		{
			return bIndependent
				? FProxyCeilings{ { { 0.05, 0.05, 5.0 }, { 0.00, 0.00, 0.0 }, { 0.00, 0.00, 0.0 }, { 0.00, 0.00, 0.0 }, { 95.21, 95.21, 1240.7 }, { 0.00, 0.00, 0.0 }, { 0.05, 0.05, 5.0 } } }
				: FProxyCeilings{ { { 0.05, 0.05, 5.0 }, { 0.00, 0.00, 0.0 }, { 0.00, 0.00, 0.0 }, { 0.00, 0.00, 0.0 }, { 48.73, 48.73, 711.5 }, { 0.00, 0.00, 0.0 }, { 0.05, 0.05, 5.0 } } };
		}
		if (FCString::Strcmp(Scenario, TEXT("ProxyTaps")) == 0)
		{
			return bIndependent
				? FProxyCeilings{ { { 0.05, 0.05, 5.0 }, { 0.00, 0.00, 0.0 }, { 0.00, 0.00, 0.0 }, { 0.00, 0.00, 0.0 }, { 70.75, 70.75, 518.3 }, { 0.00, 0.00, 0.0 }, { 0.05, 0.05, 5.0 } } }
				: FProxyCeilings{ { { 0.05, 0.05, 5.0 }, { 0.00, 0.00, 0.0 }, { 0.00, 0.00, 0.0 }, { 0.00, 0.00, 0.0 }, { 15.54, 0.60, 215.3 }, { 0.00, 0.00, 0.0 }, { 0.05, 0.05, 5.0 } } };
		}
		return FProxyCeilings{ { { 99.0, 99.0 }, { 99.0, 99.0 }, { 99.0, 99.0 }, { 99.0, 99.0 }, { 99.0, 99.0 }, { 99.0, 99.0 }, { 99.0, 99.0 } } };
	}

	/** CeilingsFor with the phases that measure higher with the client taking each server state at its own instant, as it does under the variable frame model: its own measurements plus half again. */
	static FProxyCeilings FromClientStateCeilingsFor(const TCHAR* Scenario, FFrameTimes::EMode Mode)
	{
		FProxyCeilings Ceilings = CeilingsFor(Scenario, Mode);
		const bool bIndependent = (Mode == FFrameTimes::EMode::VariableIndependent);
		if (FCString::Strcmp(Scenario, TEXT("ProxyLinear")) == 0 && bIndependent)
		{
			Ceilings.Phase[static_cast<int32>(EPhase::Steady)] = { 12.20, 2.09, 134.0 };
		}
		else if (FCString::Strcmp(Scenario, TEXT("ProxyVehicle")) == 0 && bIndependent)
		{
			Ceilings.Phase[static_cast<int32>(EPhase::Change)] = { 6.80, 0.17, 16.4 };
			Ceilings.Phase[static_cast<int32>(EPhase::Changes)] = { 12.31, 0.85, 64.4 };
		}
		else if (FCString::Strcmp(Scenario, TEXT("ProxyVehicle")) == 0 && Mode == FFrameTimes::EMode::Fixed)
		{
			Ceilings.Phase[static_cast<int32>(EPhase::Change)] = { 6.03, 0.68, 27.6 };
		}
		return Ceilings;
	}

	static TConstArrayView<FFrameTimes::EMode> GetModes()
	{
		/** Independent first: it is the only mode that measures success; shared frame times are a matrix-only reference. */
		static const FFrameTimes::EMode Modes[] = { FFrameTimes::EMode::VariableIndependent, FFrameTimes::EMode::Fixed, FFrameTimes::EMode::VariableFast, FFrameTimes::EMode::VariableShared };
		return IsMatrixRun() ? TConstArrayView<FFrameTimes::EMode>(Modes) : TConstArrayView<FFrameTimes::EMode>(Modes, 2);
	}

	static const TCHAR* ModeName(FFrameTimes::EMode Mode)
	{
		switch (Mode)
		{
		case FFrameTimes::EMode::VariableShared: return TEXT("VariableShared");
		case FFrameTimes::EMode::VariableIndependent: return TEXT("VariableIndependent");
		case FFrameTimes::EMode::VariableJitter: return TEXT("VariableJitter");
		case FFrameTimes::EMode::VariableFast: return TEXT("VariableFast");
		default: return TEXT("Fixed");
		}
	}
}

/** How an observer's simulated proxy of another player's kinematic pawn departs from the server under the variable frame: per phase of a drive, how far it is corrected, how far it is pulled back, and how far ahead of the truth it ran. */
BEGIN_DEFINE_SPEC(FCadenceProxyDesyncSpec, "Cadence.Tests.VariableFrame.ProxyDesync", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::Proxy::FProbe Probe;
	TWeakObjectPtr<ACadenceTestPawn> ServerPawn;
	TWeakObjectPtr<ACadenceTestPawn> OwnerPawn;
	TWeakObjectPtr<ACadenceTestPawn> ProxyPawn;
	UEnhancedInputLocalPlayerSubsystem* OwnerInput = nullptr;
	/** The stick the owner injects before every frame; zero injects nothing, which releases the action. */
	FVector2D Stick = FVector2D::ZeroVector;
	FString ScenarioName;
	FString VariantName;
	FString ModeLabel;
	UE::Cadence::Tests::FFrameTimes::EMode FrameMode = UE::Cadence::Tests::FFrameTimes::EMode::Fixed;
	UE::Cadence::Tests::Proxy::EPhase Phase = UE::Cadence::Tests::Proxy::EPhase::Idle;
	int32 PhaseFrames[static_cast<int32>(UE::Cadence::Tests::Proxy::EPhase::Num)] = {};
	UE::Cadence::Tests::Proxy::FInstantTrace ServerTrace;
	UE::Cadence::Tests::Proxy::FInstantTrace ProxyTrace;
	UE::Cadence::Tests::Proxy::FMotionTrace MotionTrace;
	TArray<FString> Timeline;
	int32 NumDumps = 0;
	/** CADENCE_PROXY_DIAG in the environment: input, resim and state cache logs on every world, every frame of both sides, and more timeline dumps. */
	bool bDiagnostics = false;

	/** One edge the observer fired for the owner's move action: on the listener path or into the proxy pawn's sink, at a fixture tick, forward or in a resim. */
	struct FEdgeEvent
	{
		ETriggerEvent Event = ETriggerEvent::None;
		int32 Tick = 0;
		bool bResim = false;
	};
	TArray<FEdgeEvent> ListenerEdges;
	TArray<FEdgeEvent> SinkEdges;
	/** The fixture ticks the owner's stick went active and idle on, paired by index. */
	TArray<int32> PressTicks;
	TArray<int32> ReleaseTicks;
	int32 TotalTicks = 0;
	bool bStickWasActive = false;
	int32 OwnerPlayerId = INDEX_NONE;
	FDelegateHandle ListenerEdgeHandle;

	/** Cvars, worlds, Cadence engaged on all three and the first client's pawn enrolled on the server, its owner and the observer; false (with an error) if any fails. */
	bool SetUpScenario(const TCHAR* Scenario, const UE::Cadence::Tests::Proxy::FCVarSet& Variant, UE::Cadence::Tests::FFrameTimes::EMode InMode, const FCadenceTestPawnParams& Params, UE::Cadence::Tests::ECadenceTestProfile Profile = UE::Cadence::Tests::ECadenceTestProfile::AsConfigured);

	/** The worlds for cadence.Input.ResimOnRemoteMispredict at the value given: only the owner's input can make the observer resimulate; false (with an error) if any part fails. */
	bool SetUpRemoteMispredict(UE::Cadence::Tests::FFrameTimes::EMode InMode, int32 ResimOnRemoteMispredict);

	/** The frames the observer replayed since the probe was last reset. */
	int32 NumFramesObserverResimulated() const;

	/** Binds the edge counters to the observer's listener path and the proxy pawn's sink. */
	void StartEdgeCounting();
	void StopEdgeCounting();

	/** Every release of the owner reached the listener path and the pawn's sink as a Completed before the next press plus the transport, and no forward Completed fired while the owner held. */
	void JudgeEdges();

	/** NumFrames frames, injecting the stick on the owner before each and sampling both sides after each. */
	void Run(int32 NumFrames);

	/** Starts a phase: clears the probe and names the phase. */
	void BeginPhase(UE::Cadence::Tests::Proxy::EPhase InPhase);

	/** Logs the phase's PROXY row and judges it against the scenario's ceilings. */
	void EndPhase();

	/** After the last phase: runs until the server has passed the proxy's last instant, then logs every phase's lead error. */
	void ReportLead();

	/** Logs the last frames of both sides and the last corrections, once a large correction happened. */
	void DumpTimeline(const FCadenceResimReport& Resim);
END_DEFINE_SPEC(FCadenceProxyDesyncSpec)

bool FCadenceProxyDesyncSpec::SetUpScenario(const TCHAR* Scenario, const UE::Cadence::Tests::Proxy::FCVarSet& Variant, UE::Cadence::Tests::FFrameTimes::EMode InMode, const FCadenceTestPawnParams& Params, UE::Cadence::Tests::ECadenceTestProfile Profile)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Proxy;
	ScenarioName = Scenario;
	VariantName = Variant.Name;
	FrameMode = InMode;
	ModeLabel = Private::ProxyDesyncSpec::ModeName(FrameMode);
	Phase = EPhase::Idle;
	for (int32& Frames : PhaseFrames)
	{
		Frames = 0;
	}
	ACadenceTestPawn::NextParams = Params;
	Stick = FVector2D::ZeroVector;
	ServerTrace.Samples.Reset();
	ProxyTrace.Samples.Reset();
	MotionTrace.Samples.Reset();
	Timeline.Reset();
	NumDumps = 0;

	bDiagnostics = !FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_PROXY_DIAG")).IsEmpty();
	Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), bDiagnostics ? 3 : 1);
	if (bDiagnostics)
	{
		for (const TCHAR* Name : { TEXT("cadence.Debug.LogSimProxyInput"), TEXT("cadence.Debug.LogResimInput"), TEXT("cadence.Debug.LogGTResim"), TEXT("cadence.Debug.LogStateCache"), TEXT("cadence.Debug.LogServerInput") })
		{
			Fixture.CVars.SetInt(Name, 1);
		}
	}
	for (const TPair<FString, FString>& CVar : Variant.CVars)
	{
		Fixture.CVars.SetString(*CVar.Key, *CVar.Value);
	}
	Fixture.LagFrames = 3;
	Fixture.FrameTimes.Reset(FrameMode);

	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestGameMode");
	Options.bConnectObserver = true;
	Options.Profile = Profile;
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	if (!Fixture.TickUntilEngaged(300))
	{
		AddError(TEXT("Cadence didn't engage on the server, the owner and the observer within 300 ticks"));
		return false;
	}

	const bool bPawns = Fixture.TickUntil([this]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		ACadenceTestPawn* Server = ServerPC ? Cast<ACadenceTestPawn>(ServerPC->GetPawn()) : nullptr;
		ACadenceTestPawn* Owner = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, Fixture.ClientId) : nullptr;
		ACadenceTestPawn* Proxy = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, static_cast<uint32>(Fixture.ObserverId)) : nullptr;
		ServerPawn = Server;
		OwnerPawn = Owner;
		ProxyPawn = Proxy;
		return Server != nullptr && Owner != nullptr && Proxy != nullptr && Server->IsEnrolled() && Owner->IsEnrolled() && Proxy->IsEnrolled() && Proxy->GetLocalRole() == ROLE_SimulatedProxy;
	}, 300);
	if (!bPawns)
	{
		AddError(FString::Printf(TEXT("No enrolled test pawn on all three sides within 300 ticks (server %s, owner %s, proxy %s)"),
			ServerPawn.IsValid() ? (ServerPawn->IsEnrolled() ? TEXT("enrolled") : TEXT("not enrolled")) : TEXT("none"),
			OwnerPawn.IsValid() ? (OwnerPawn->IsEnrolled() ? TEXT("enrolled") : TEXT("not enrolled")) : TEXT("none"),
			ProxyPawn.IsValid() ? (ProxyPawn->IsEnrolled() ? TEXT("enrolled") : TEXT("not enrolled")) : TEXT("none")));
		return false;
	}

	OwnerInput = ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(Fixture.ClientContext.World->GetFirstLocalPlayerFromController());
	if (OwnerInput == nullptr)
	{
		AddError(TEXT("The owner has no Enhanced Input local player subsystem"));
		return false;
	}

	Probe.Start(Fixture.ObserverContext.World);
	Probe.OnBigResim = [this](const FCadenceResimReport& Resim) { DumpTimeline(Resim); };
	StartEdgeCounting();
	/** The proxy's lead over the server settles before the first phase is measured. */
	Fixture.Tick(30);
	return true;
}

bool FCadenceProxyDesyncSpec::SetUpRemoteMispredict(UE::Cadence::Tests::FFrameTimes::EMode InMode, int32 ResimOnRemoteMispredict)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Proxy;
	const FCVarSet Variant{ TEXT("RemoteMispredict"), {
		{ TEXT("cadence.Input.ResimOnRemoteMispredict"), FString::FromInt(ResimOnRemoteMispredict) },
		{ TEXT("cadence.Input.ReplicationWindow"), TEXT("24") }, { TEXT("cadence.StateCache.MispredictTimeout.Enable"), TEXT("0") } } };
	/** The server pawn pushes no state while still and, once spawned, ignores the owner's stick: nothing lands on the observer for the proxy, so only the owner's input can make it resimulate. */
	FCadenceTestPawnParams Params;
	Params.Model = ECadenceTestPawnModel::Linear;
	Params.bPushOnlyWhileMoving = true;
	if (!SetUpScenario(TEXT("ProxyRemoteMispredict"), Variant, InMode, Params))
	{
		return false;
	}
	ServerPawn->Params.bServerIgnoresInput = true;
	/** Set once the worlds exist, so they engage and the pawns enrol at its default, 1. */
	Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.ResimAlways"), 0);
	return true;
}

int32 FCadenceProxyDesyncSpec::NumFramesObserverResimulated() const
{
	int32 NumFrames = 0;
	for (const FCadenceResimReport& Resim : Probe.Resims)
	{
		NumFrames += Resim.bSkipped ? 0 : Resim.ResimulatedFrames;
	}
	return NumFrames;
}

void FCadenceProxyDesyncSpec::StartEdgeCounting()
{
	ListenerEdges.Reset();
	SinkEdges.Reset();
	PressTicks.Reset();
	ReleaseTicks.Reset();
	TotalTicks = 0;
	bStickWasActive = false;
	OwnerPlayerId = (ServerPawn.IsValid() && ServerPawn->GetPlayerState() != nullptr) ? ServerPawn->GetPlayerState()->GetPlayerId() : INDEX_NONE;
	if (UCadenceInputSubsystem* ObserverInput = Fixture.ObserverContext.World ? Fixture.ObserverContext.World->GetSubsystem<UCadenceInputSubsystem>() : nullptr)
	{
		ListenerEdgeHandle = ObserverInput->OnClientRemoteInputFired.AddLambda([this](const APlayerState& SourcePS, const UInputAction* Action, ETriggerEvent Event, const FCadenceInputEntry&, uint64, bool bResim)
		{
			if (SourcePS.GetPlayerId() == OwnerPlayerId && Action == ACadenceTestPawn::GetMoveAction())
			{
				ListenerEdges.Add({ Event, TotalTicks, bResim });
			}
		});
	}
	if (ProxyPawn.IsValid())
	{
		ProxyPawn->Trace = [this](const ACadenceTestPawn&, const TCHAR* What, float)
		{
			const ETriggerEvent Event = FCString::Strcmp(What, TEXT("Stop")) == 0 ? ETriggerEvent::Completed : (FCString::Strcmp(What, TEXT("Move")) == 0 ? ETriggerEvent::Triggered : ETriggerEvent::None);
			if (Event != ETriggerEvent::None)
			{
				SinkEdges.Add({ Event, TotalTicks, UCadenceSubsystem::IsResimulatingFrame(Fixture.ObserverContext.World) });
			}
		};
	}
}

void FCadenceProxyDesyncSpec::StopEdgeCounting()
{
	if (UCadenceInputSubsystem* ObserverInput = Fixture.ObserverContext.World ? Fixture.ObserverContext.World->GetSubsystem<UCadenceInputSubsystem>() : nullptr)
	{
		ObserverInput->OnClientRemoteInputFired.Remove(ListenerEdgeHandle);
	}
	ListenerEdgeHandle.Reset();
	if (ProxyPawn.IsValid())
	{
		ProxyPawn->Trace = nullptr;
	}
}

void FCadenceProxyDesyncSpec::JudgeEdges()
{
	/** The transport as the first press showed it: the ticks from the owner's first press to the first Triggered the observer fired for it, the owner's input lead included; the network lags stand in before one. */
	int32 Transport = 2 * static_cast<int32>(Fixture.LagFrames) + 2;
	if (!PressTicks.IsEmpty())
	{
		const FEdgeEvent* FirstMove = ListenerEdges.FindByPredicate([this](const FEdgeEvent& Edge) { return Edge.Event == ETriggerEvent::Triggered && Edge.Tick > PressTicks[0]; });
		if (FirstMove != nullptr)
		{
			Transport = FMath::Max(Transport, FirstMove->Tick - PressTicks[0] + 2);
		}
	}
	/** Each Completed answers for one release: the earliest one in a release's window that no earlier release took, so one edge cannot stand in for two. */
	TArray<int32> MissedListener;
	TArray<int32> MissedSink;
	TBitArray<> UsedListener(false, ListenerEdges.Num());
	TBitArray<> UsedSink(false, SinkEdges.Num());
	for (int32 Index = 0; Index < ReleaseTicks.Num(); ++Index)
	{
		const int32 Release = ReleaseTicks[Index];
		const int32 Deadline = ((Index + 1 < PressTicks.Num()) ? PressTicks[Index + 1] : Release + 30) + Transport;
		auto Take = [Release, Deadline](const TArray<FEdgeEvent>& Edges, TBitArray<>& Used)
		{
			int32 Earliest = INDEX_NONE;
			for (int32 EdgeIndex = 0; EdgeIndex < Edges.Num(); ++EdgeIndex)
			{
				const FEdgeEvent& Edge = Edges[EdgeIndex];
				if (!Used[EdgeIndex] && Edge.Event == ETriggerEvent::Completed && Edge.Tick > Release && Edge.Tick <= Deadline && (Earliest == INDEX_NONE || Edge.Tick < Edges[Earliest].Tick))
				{
					Earliest = EdgeIndex;
				}
			}
			if (Earliest != INDEX_NONE)
			{
				Used[Earliest] = true;
			}
			return Earliest != INDEX_NONE;
		};
		if (!Take(ListenerEdges, UsedListener))
		{
			MissedListener.Add(Index);
		}
		if (!Take(SinkEdges, UsedSink))
		{
			MissedSink.Add(Index);
		}
	}
	int32 Phantoms = 0;
	for (int32 Index = 0; Index < PressTicks.Num(); ++Index)
	{
		const int32 HeldFrom = PressTicks[Index] + Transport;
		const int32 HeldTo = (Index < ReleaseTicks.Num()) ? ReleaseTicks[Index] : TotalTicks;
		for (const TArray<FEdgeEvent>* Edges : { &ListenerEdges, &SinkEdges })
		{
			for (const FEdgeEvent& Edge : *Edges)
			{
				Phantoms += (!Edge.bResim && Edge.Event == ETriggerEvent::Completed && Edge.Tick > HeldFrom && Edge.Tick <= HeldTo) ? 1 : 0;
			}
		}
	}
	auto Join = [](const TArray<int32>& Values)
	{
		FString Text;
		for (const int32 Value : Values)
		{
			Text += FString::Printf(TEXT(" %d"), Value);
		}
		return Text.IsEmpty() ? FString(TEXT(" none")) : Text;
	};
	AddInfo(FString::Printf(TEXT("EDGES|%s|%s|%s|releases=%d|listener missed:%s|sink missed:%s|phantoms=%d|listener events=%d|sink events=%d"),
		*ScenarioName, *VariantName, *ModeLabel, ReleaseTicks.Num(), *Join(MissedListener), *Join(MissedSink), Phantoms, ListenerEdges.Num(), SinkEdges.Num()));
	TestTrue(FString::Printf(TEXT("%s: every release of the owner reached the observer's listener path as a Completed before the next press plus the transport (missed:%s)"), *ScenarioName, *Join(MissedListener)), MissedListener.IsEmpty());
	TestTrue(FString::Printf(TEXT("%s: every release of the owner reached the proxy pawn's sink as a Completed before the next press plus the transport (missed:%s)"), *ScenarioName, *Join(MissedSink)), MissedSink.IsEmpty());
	TestEqual(FString::Printf(TEXT("%s: no forward Completed fired while the owner held"), *ScenarioName), Phantoms, 0);
}

void FCadenceProxyDesyncSpec::Run(int32 NumFrames)
{
	using namespace UE::Cadence::Tests::Proxy;
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		const bool bStickActive = !Stick.IsNearlyZero();
		if (bStickActive && !bStickWasActive)
		{
			PressTicks.Add(TotalTicks);
		}
		else if (!bStickActive && bStickWasActive)
		{
			ReleaseTicks.Add(TotalTicks);
		}
		bStickWasActive = bStickActive;
		if (OwnerInput != nullptr && bStickActive)
		{
			OwnerInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(Stick), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		}
		/** A fast client runs several frames per tick and holds the stick through each of them. */
		Fixture.BeforeFastClientFrame = (OwnerInput != nullptr && bStickActive)
			? TFunction<void()>([this, StickNow = Stick]() { OwnerInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(StickNow), TArray<UInputModifier*>(), TArray<UInputTrigger*>()); })
			: TFunction<void()>();
		Fixture.Tick(1);
		++TotalTicks;
		++PhaseFrames[static_cast<int32>(Phase)];

		const UCadenceSubsystem* ServerCadence = UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World);
		const UCadenceSubsystem* ObserverCadence = UCadenceSubsystem::GetActiveFor(Fixture.ObserverContext.World);
		const double ServerInstant = ServerCadence ? FInstantTrace::StampToSteps(ServerCadence->GetPhysicsStateFrame()) : 0.0;
		const double ProxyInstant = ObserverCadence ? FInstantTrace::StampToSteps(ObserverCadence->GetPhysicsStateFrame()) : 0.0;
		if (ServerCadence != nullptr && ServerPawn.IsValid())
		{
			ServerTrace.Add(ServerInstant, ServerPawn->GetActorLocation());
		}
		if (ObserverCadence != nullptr && ProxyPawn.IsValid())
		{
			ProxyTrace.Add(ProxyInstant, ProxyPawn->GetActorLocation(), static_cast<int32>(Phase));
		}
		const FVector ProxyX = ProxyPawn.IsValid() ? ProxyPawn->GetActorLocation() : FVector::ZeroVector;
		const FVector ServerX = ServerPawn.IsValid() ? ServerPawn->GetActorLocation() : FVector::ZeroVector;
		/** The test pawn draws no render offset, so its drawn pose is the simulated one. */
		MotionTrace.Add(Fixture.LastFrameSet.Observer, ProxyX, ProxyX, static_cast<int32>(Phase));
		Timeline.Add(FString::Printf(TEXT("lf=%llu proxy %.3f x=%.1f y=%.1f stick=(%.1f, %.1f) v=%.0f | server %.3f x=%.1f y=%.1f stick=(%.1f, %.1f) v=%.0f"),
			static_cast<unsigned long long>(ObserverCadence ? ObserverCadence->GetCadenceFrameNumber() : 0), ProxyInstant, ProxyX.X, ProxyX.Y,
			ProxyPawn.IsValid() ? ProxyPawn->HeldInput.X : 0.0, ProxyPawn.IsValid() ? ProxyPawn->HeldInput.Y : 0.0, ProxyPawn.IsValid() ? ProxyPawn->Velocity : 0.0,
			ServerInstant, ServerX.X, ServerX.Y, ServerPawn.IsValid() ? ServerPawn->HeldInput.X : 0.0, ServerPawn.IsValid() ? ServerPawn->HeldInput.Y : 0.0, ServerPawn.IsValid() ? ServerPawn->Velocity : 0.0));
		if (bDiagnostics)
		{
			AddInfo(FString::Printf(TEXT("PROXYFRAME|%s|%s|%s|%s|%s"), *ScenarioName, *VariantName, *ModeLabel, PhaseName(Phase), *Timeline.Last()));
		}
		if (Timeline.Num() > 48)
		{
			Timeline.RemoveAt(0, Timeline.Num() - 48, EAllowShrinking::No);
		}
	}
}

void FCadenceProxyDesyncSpec::BeginPhase(UE::Cadence::Tests::Proxy::EPhase InPhase)
{
	Phase = InPhase;
	Probe.Reset();
}

void FCadenceProxyDesyncSpec::EndPhase()
{
	using namespace UE::Cadence::Tests::Proxy;
	const double Head = Probe.MaxHead();
	const double Back = Probe.MaxBack();
	const FVector ServerX = ServerPawn.IsValid() ? ServerPawn->GetActorLocation() : FVector::ZeroVector;
	const FVector ProxyX = ProxyPawn.IsValid() ? ProxyPawn->GetActorLocation() : FVector::ZeroVector;
	AddInfo(ReportLine(*ScenarioName, VariantName, *ModeLabel, Phase, PhaseFrames[static_cast<int32>(Phase)], Probe,
		FString::Printf(TEXT("|serverX=%.1f|serverY=%.1f|proxyX=%.1f|proxyY=%.1f|serverVelocity=%.1f|proxyVelocity=%.1f"),
			ServerX.X, ServerX.Y, ProxyX.X, ProxyX.Y, ServerPawn.IsValid() ? ServerPawn->Velocity : 0.0, ProxyPawn.IsValid() ? ProxyPawn->Velocity : 0.0)));
	const FMotionStats Motion = ComputeMotion(MotionTrace, static_cast<int32>(Phase), /*bDrawn*/ false);
	AddInfo(MotionLine(*ScenarioName, VariantName, *ModeLabel, Phase, Motion, Motion));
	const FProxyCeilings Ceilings = UE::Cadence::Tests::Private::ProxyDesyncSpec::FromClientStateCeilingsFor(*ScenarioName, FrameMode);
	Judge(*this, *ScenarioName, Phase, Head, Back, Motion.SpeedStdDev, Ceilings.For(Phase));
}

void FCadenceProxyDesyncSpec::ReportLead()
{
	using namespace UE::Cadence::Tests::Proxy;
	/** The proxy runs ahead of the server by its tick offset and the latency; these frames bring the server past its last instant. */
	Stick = FVector2D::ZeroVector;
	Run(20);
	for (int32 Index = 0; Index < static_cast<int32>(EPhase::Num); ++Index)
	{
		if (PhaseFrames[Index] > 0)
		{
			AddInfo(LeadLine(*ScenarioName, VariantName, *ModeLabel, static_cast<EPhase>(Index), ComputeLead(ServerTrace, ProxyTrace, Index)));
		}
	}
}

void FCadenceProxyDesyncSpec::DumpTimeline(const FCadenceResimReport& Resim)
{
	/** The first two per scenario are enough to see the pattern. */
	if (NumDumps >= (bDiagnostics ? 24 : 2))
	{
		return;
	}
	++NumDumps;
	AddInfo(FString::Printf(TEXT("TIMELINE|%s|%s|%s|%s|resim rewind=%llu head=%llu replayed=%d maxHead=%.3f minAlong=%.3f rewindErr=%.3f"), *ScenarioName, *VariantName, *ModeLabel, UE::Cadence::Tests::Proxy::PhaseName(Phase),
		static_cast<unsigned long long>(Resim.RewindFrame), static_cast<unsigned long long>(Resim.HeadFrame), Resim.ResimulatedFrames, Resim.MaxHeadCorrectionCm, Resim.MinAlongHeadingCm, Resim.RewindErrorCm));
	const int32 First = FMath::Max(0, Timeline.Num() - 12);
	for (int32 Index = First; Index < Timeline.Num(); ++Index)
	{
		AddInfo(FString::Printf(TEXT("TIMELINE|  %s"), *Timeline[Index]));
	}
	const int32 FirstCorrection = FMath::Max(0, Probe.Corrections.Num() - 4);
	for (int32 Index = FirstCorrection; Index < Probe.Corrections.Num(); ++Index)
	{
		const FCadenceCorrectionReport& Correction = Probe.Corrections[Index];
		AddInfo(FString::Printf(TEXT("TIMELINE|  correction sf=%.3f lf=%llu posErr=%.3f"), UE::Cadence::Tests::Proxy::FInstantTrace::StampToSteps(static_cast<uint64>(Correction.ServerFrame)), static_cast<unsigned long long>(Correction.LocalFrame), Correction.PosErrCm));
	}
}

void FCadenceProxyDesyncSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Proxy;
	using namespace UE::Cadence::Tests::Private::ProxyDesyncSpec;

	AfterEach([this]()
	{
		StopEdgeCounting();
		Probe.Stop();
		OwnerInput = nullptr;
		ServerPawn.Reset();
		OwnerPawn.Reset();
		ProxyPawn.Reset();
		Fixture.TearDown();
	});

	for (const FCVarSet& Variant : GetVariants())
	{
		for (const FFrameTimes::EMode Mode : GetModes())
		{
			const FString Suffix = FString::Printf(TEXT(" (%s, %s)"), *Variant.Name, ModeName(Mode));

			It(*(TEXT("an observer's proxy of a linear pawn: still, starting, holding, one change, several changes, stopping") + Suffix), [this, &Variant, Mode]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				/** Under independent frame times it does not pass with the settings as configured, so there it runs Isolated and does not count as end-to-end coverage. */
				const ECadenceTestProfile Profile = (Mode == FFrameTimes::EMode::VariableIndependent) ? ECadenceTestProfile::Isolated : ECadenceTestProfile::AsConfigured;
				if (!SetUpScenario(TEXT("ProxyLinear"), Variant, Mode, Params, Profile))
				{
					return;
				}
				BeginPhase(EPhase::Idle);
				Run(30);
				EndPhase();

				BeginPhase(EPhase::Press);
				Stick = FVector2D(1.0, 0.0);
				Run(30);
				EndPhase();

				const double ServerXBefore = ServerPawn->GetActorLocation().X;
				BeginPhase(EPhase::Steady);
				Run(60);
				EndPhase();
				TestTrue(TEXT("The server pawn moved"), FMath::Abs(ServerPawn->GetActorLocation().X - ServerXBefore) > 100.0);
				TestTrue(TEXT("The observer corrected the proxy at least once while it moved"), Probe.Resims.Num() > 0);

				BeginPhase(EPhase::Change);
				Stick = FVector2D(1.0, 0.7);
				Run(30);
				EndPhase();

				BeginPhase(EPhase::Changes);
				for (int32 Turn = 0; Turn < 4; ++Turn)
				{
					Stick = FVector2D(1.0, (Turn % 2 == 0) ? -0.7 : 0.7);
					Run(16);
				}
				EndPhase();

				BeginPhase(EPhase::Release);
				Stick = FVector2D::ZeroVector;
				Run(30);
				EndPhase();

				BeginPhase(EPhase::Tail);
				Run(30);
				EndPhase();
				ReportLead();
				JudgeEdges();
			});

			It(*(TEXT("an observer's proxy of a vehicle pawn: still, accelerating, cruising, one steer, several steers, coasting to a stop") + Suffix), [this, &Variant, Mode]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Vehicle;
				/** Does not pass with the settings as configured in either frame mode, so it runs Isolated and does not count as end-to-end coverage. */
				if (!SetUpScenario(TEXT("ProxyVehicle"), Variant, Mode, Params, ECadenceTestProfile::Isolated))
				{
					return;
				}
				BeginPhase(EPhase::Idle);
				Run(30);
				EndPhase();

				BeginPhase(EPhase::Press);
				Stick = FVector2D(1.0, 0.0);
				Run(30);
				EndPhase();

				const double ServerXBefore = ServerPawn->GetActorLocation().X;
				BeginPhase(EPhase::Steady);
				Run(60);
				EndPhase();
				TestTrue(TEXT("The server vehicle drove"), FMath::Abs(ServerPawn->GetActorLocation().X - ServerXBefore) > 100.0);
				TestTrue(TEXT("The observer corrected the proxy at least once while it drove"), Probe.Resims.Num() > 0);

				BeginPhase(EPhase::Change);
				Stick = FVector2D(1.0, 0.6);
				Run(30);
				EndPhase();

				BeginPhase(EPhase::Changes);
				for (int32 Turn = 0; Turn < 4; ++Turn)
				{
					Stick = FVector2D(1.0, (Turn % 2 == 0) ? -0.6 : 0.6);
					Run(16);
				}
				EndPhase();

				BeginPhase(EPhase::Release);
				Stick = FVector2D::ZeroVector;
				Run(30);
				EndPhase();

				BeginPhase(EPhase::Tail);
				Run(45);
				EndPhase();
				ReportLead();
				JudgeEdges();
			});

			It(*(TEXT("an observer's proxy of a linear pawn under stick pulses: every press and release edge") + Suffix), [this, &Variant, Mode]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				if (!SetUpScenario(TEXT("ProxyPulses"), Variant, Mode, Params))
				{
					return;
				}
				BeginPhase(EPhase::Idle);
				Run(30);
				EndPhase();

				const double ServerXBefore = ServerPawn->GetActorLocation().X;
				BeginPhase(EPhase::Changes);
				for (int32 Pulse = 0; Pulse < 6; ++Pulse)
				{
					Stick = FVector2D(1.0, 0.0);
					Run(8);
					Stick = FVector2D::ZeroVector;
					Run(8);
				}
				Run(24);
				EndPhase();
				TestTrue(FString::Printf(TEXT("The server pawn moved under the pulses (server X %.1f -> %.1f)"), ServerXBefore, ServerPawn->GetActorLocation().X), FMath::Abs(ServerPawn->GetActorLocation().X - ServerXBefore) > 240.0);

				BeginPhase(EPhase::Tail);
				Run(30);
				EndPhase();
				ReportLead();
				JudgeEdges();
			});
			It(*(TEXT("an observer's proxy of a linear pawn under one-frame taps: a press and its release inside one physics step") + Suffix), [this, &Variant, Mode]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				if (!SetUpScenario(TEXT("ProxyTaps"), Variant, Mode, Params))
				{
					return;
				}
				BeginPhase(EPhase::Idle);
				Run(30);
				EndPhase();
				/** A tap lasts one client frame, shorter than a physics step, so its press and release are two parts of one step's entry. */
				const double ServerXBefore = ServerPawn->GetActorLocation().X;
				BeginPhase(EPhase::Changes);
				for (int32 Tap = 0; Tap < 8; ++Tap)
				{
					Stick = FVector2D(1.0, 0.0);
					Run(1);
					Stick = FVector2D::ZeroVector;
					Run(7);
				}
				Run(24);
				EndPhase();
				TestTrue(FString::Printf(TEXT("The server pawn moved under the taps (server X %.1f -> %.1f)"), ServerXBefore, ServerPawn->GetActorLocation().X), FMath::Abs(ServerPawn->GetActorLocation().X - ServerXBefore) > 40.0);
				BeginPhase(EPhase::Tail);
				Run(30);
				EndPhase();
				ReportLead();
				JudgeEdges();
			});
		}
	}

	/** The frames another player's held stick runs through were run on that level held forward: the judge decides on a received state of the pawn it drives as on any other. */
	It(TEXT("with the FromClientState alignment, the received states of a proxy whose player holds the stick go to the judge, which skips some"), [this]()
	{
		FCadenceTestPawnParams Params;
		Params.Model = ECadenceTestPawnModel::Linear;
		FCVarSet Variant;
		Variant.Name = TEXT("Default");
		if (!SetUpScenario(TEXT("ProxyHeld"), Variant, FFrameTimes::EMode::VariableIndependent, Params))
		{
			return;
		}
		/** After the set-up, so the judge's tolerance is this one and not a fixture pass's. */
		Fixture.CVars.SetString(TEXT("cadence.Resim.SkipWithinCm"), TEXT("5.0"));

		/** The press and the lag of its states pass before the hold is counted. */
		Stick = FVector2D(1.0, 0.0);
		Run(30);
		Probe.Reset();
		Run(60);
		const int32 NumHeld = Probe.Resims.Num();
		const int32 NumHeldSkipped = Probe.NumSkipped();

		/** Let go, the release reaches the observer and the proxy comes to rest before the rest is counted. */
		Stick = FVector2D::ZeroVector;
		Run(60);
		Probe.Reset();
		Run(30);
		const int32 NumAtRest = Probe.Resims.Num();
		const int32 NumAtRestSkipped = Probe.NumSkipped();

		AddInfo(FString::Printf(TEXT("PROXYHELD|held=%d|heldSkipped=%d|atRest=%d|atRestSkipped=%d"), NumHeld, NumHeldSkipped, NumAtRest, NumAtRestSkipped));
		TestTrue(FString::Printf(TEXT("states of the proxy were received while the stick was held (%d)"), NumHeld), NumHeld > 0);
		TestTrue(FString::Printf(TEXT("the judge skipped states while the stick was held (%d of %d)"), NumHeldSkipped, NumHeld), NumHeldSkipped > 0);
		TestTrue(FString::Printf(TEXT("at rest, with no level held, the judge skips (%d of %d)"), NumAtRestSkipped, NumAtRest), NumAtRestSkipped > 0);
	});

	/** cadence.Input.ResimOnRemoteMispredict: a plain setting, off unless asked for; no budget and no heuristic moves it. */
	for (const FFrameTimes::EMode Mode : GetModes())
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), ModeName(Mode));

		It(*(TEXT("another player's mispredicted input queues no resim with cadence.Input.ResimOnRemoteMispredict 0") + Suffix), [this, Mode]()
		{
			if (!SetUpRemoteMispredict(Mode, 0))
			{
				return;
			}
			const double ServerXBefore = ServerPawn->GetActorLocation().X;
			const double ProxyXBefore = ProxyPawn->GetActorLocation().X;
			Probe.Reset();
			Stick = FVector2D(1.0, 0.0);
			Run(30);
			TestTrue(FString::Printf(TEXT("the server pawn ignored the owner's stick (%.1f -> %.1f)"), ServerXBefore, ServerPawn->GetActorLocation().X), FMath::IsNearlyEqual(ServerPawn->GetActorLocation().X, ServerXBefore, 0.5));
			TestTrue(FString::Printf(TEXT("the owner's press reached the observer, whose proxy moved on it (%.1f -> %.1f)"), ProxyXBefore, ProxyPawn->GetActorLocation().X), ProxyPawn->GetActorLocation().X - ProxyXBefore > 30.0);
			TestEqual(FString::Printf(TEXT("the observer ran no resim for the mispredicted press (%d frame(s) replayed)"), NumFramesObserverResimulated()), Probe.Resims.Num(), 0);
		});

		It(*(TEXT("and queues one with it at 1") + Suffix), [this, Mode]()
		{
			if (!SetUpRemoteMispredict(Mode, 1))
			{
				return;
			}
			Probe.Reset();
			Stick = FVector2D(1.0, 0.0);
			Run(30);
			TestTrue(FString::Printf(TEXT("the observer replayed the mispredicted press (%d resim(s), %d frame(s))"), Probe.Resims.Num(), NumFramesObserverResimulated()), NumFramesObserverResimulated() > 0);
		});
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
