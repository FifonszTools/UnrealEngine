// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceReportsModularTest.h"

#include "Algo/Count.h"
#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Components/SceneComponent.h"
#include "E2E/MTFEnv.h"
#include "E2E/MTFRoles.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CadenceReportsModularTest)

namespace UE::Cadence::ModularTests::Private
{
	/** Client-side state; under MultiProcess it lives in the client worker, so only the client ops below read it. */
	TWeakObjectPtr<UWorld> GClientWorld;
	TWeakObjectPtr<AActor> GTracked;
	int32 GTrackedSourceId = INDEX_NONE;
	TArray<FCadenceCorrectionReport> GCorrections;
	TArray<FCadenceResimReport> GResims;
	uint64 GTrackedAtFrame = 0;
	uint64 GCorrectedFrame = 0;
	FDelegateHandle GCorrectionHandle;
	FDelegateHandle GResimHandle;

	/** A cvar SetCadenceCVars changed: its value and priority before, and the priority the set used. */
	struct FSavedCVar
	{
		IConsoleVariable* CVar = nullptr;
		const TCHAR* Name = nullptr;
		FString Value;
		EConsoleVariableFlags Priority = ECVF_SetByConstructor;
		EConsoleVariableFlags SetPriority = ECVF_SetByCode;
	};

	/** What SetCadenceCVars changed in this worker, so RestoreCadenceCVars can put it back (the warm pool keeps workers for later suites). */
	TArray<FSavedCVar> GSavedCVars;

	EConsoleVariableFlags GetPriority(const IConsoleVariable& CVar)
	{
		return static_cast<EConsoleVariableFlags>(static_cast<uint32>(CVar.GetFlags()) & ECVF_SetByMask);
	}

	/**
	 * Cadence Variable Tick with state replication and game-thread resim, as the CadenceTests fixture runs it, plus the reports. ResimAlways stays
	 * off: only a divergence above the state cache's thresholds queues a resim, so a resim report shows the correction caused it.
	 */
	void SetCadenceCVars()
	{
		static const TPair<const TCHAR*, int32> CVars[] = {
			{ TEXT("cadence.Enable"), 1 }, { TEXT("cadence.FrameModel"), 1 }, { TEXT("cadence.Input.Enable"), 1 },
			{ TEXT("cadence.Input.FilterBySubscription"), 0 }, { TEXT("cadence.ClientPrediction"), 1 }, { TEXT("cadence.CoupledPhysics"), 0 },
			{ TEXT("cadence.VariableFrame.ResimAlways"), 0 }, { TEXT("cadence.Debug.Reports"), 1 },
		};
		GSavedCVars.Reset();
		for (const TPair<const TCHAR*, int32>& Entry : CVars)
		{
			if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Entry.Key))
			{
				// At least code priority, and never above the priority it already has (a console-priority set would pin it for later suites).
				const EConsoleVariableFlags Priority = GetPriority(*CVar);
				const EConsoleVariableFlags SetPriority = static_cast<EConsoleVariableFlags>(FMath::Max(static_cast<uint32>(Priority), static_cast<uint32>(ECVF_SetByCode)));
				GSavedCVars.Add({ CVar, Entry.Key, CVar->GetString(), Priority, SetPriority });
				CVar->Set(Entry.Value, SetPriority);
			}
		}
	}

	void RestoreCadenceCVars()
	{
		for (int32 Index = GSavedCVars.Num() - 1; Index >= 0; --Index)
		{
			const FSavedCVar& Saved = GSavedCVars[Index];
			// The set raised the priority: remove its entry, so the cvar falls back to the value and priority it had (a role override MTF can
			// unset later). Setting the old value back at code priority would pin it there for later suites in this worker.
			if (static_cast<uint32>(Saved.SetPriority) > static_cast<uint32>(Saved.Priority))
			{
				Saved.CVar->Unset(Saved.SetPriority);
				continue;
			}
			Saved.CVar->Set(*Saved.Value, Saved.SetPriority);
		}
		GSavedCVars.Reset();
	}

	/** Restores the cvars and lists every one whose value or priority isn't what it was before SetCadenceCVars; empty when all are back. */
	FString RestoreCadenceCVarsAndCheck()
	{
		const TArray<FSavedCVar> Before = GSavedCVars;
		RestoreCadenceCVars();
		FString Mismatches;
		for (const FSavedCVar& Saved : Before)
		{
			if (Saved.CVar->GetString() != Saved.Value || GetPriority(*Saved.CVar) != Saved.Priority)
			{
				Mismatches += FString::Printf(TEXT("%s%s (value %s, was %s; priority 0x%x, was 0x%x)"), Mismatches.IsEmpty() ? TEXT("") : TEXT(", "),
					Saved.Name, *Saved.CVar->GetString(), *Saved.Value, static_cast<uint32>(GetPriority(*Saved.CVar)), static_cast<uint32>(Saved.Priority));
			}
		}
		return Mismatches;
	}

	bool IsCadenceActive(UWorld* World)
	{
		return UCadenceSubsystem::GetActiveFor(World) != nullptr && UCadenceStateCacheSubsystem::GetActiveFor(World) != nullptr;
	}

	/** A recent client frame whose slot has a server stamp, and the server frame that maps onto it; false if none. */
	bool FindStampedFrame(UWorld* World, uint64& OutLocalFrame, int32& OutServerFrame)
	{
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(World);
		if (StateCache == nullptr || StepSeconds <= 0.0)
		{
			return false;
		}
		const uint64 Current = UCadenceSubsystem::GetCadenceFrameNumber(World);
		for (uint64 Back = 2; Back < 10 && Back < Current; ++Back)
		{
			const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Current - Back);
			if (Meta == nullptr || Meta->ServerStamp == INDEX_NONE)
			{
				continue;
			}
			const int32 ServerFrame = static_cast<int32>(UCadenceSubsystem::EncodeStamp(Meta->ServerStamp, Meta->CarrySeconds / StepSeconds));
			uint64 Mapped = 0;
			if (StateCache->MapServerFrameToLocal(ServerFrame, Mapped))
			{
				OutLocalFrame = Mapped;
				OutServerFrame = ServerFrame;
				return true;
			}
		}
		return false;
	}

	/** Resims that rewound to the corrected frame and replayed (not skipped as within the prediction). */
	int32 CountResimsAtCorrectedFrame()
	{
		return static_cast<int32>(Algo::CountIf(GResims, [](const FCadenceResimReport& Report) { return Report.RewindFrame == GCorrectedFrame && !Report.bSkipped; }));
	}

	void StopListening()
	{
		UE::Cadence::Reports::OnCorrection().Remove(GCorrectionHandle);
		UE::Cadence::Reports::OnResim().Remove(GResimHandle);
		GCorrectionHandle.Reset();
		GResimHandle.Reset();
		if (UCadenceStateCacheSubsystem* StateCache = GClientWorld.IsValid() ? UCadenceStateCacheSubsystem::GetActiveFor(GClientWorld.Get()) : nullptr)
		{
			if (GTrackedSourceId != INDEX_NONE)
			{
				StateCache->UnregisterSource(GTrackedSourceId);
			}
		}
		if (AActor* Actor = GTracked.Get())
		{
			Actor->Destroy();
		}
		GTrackedSourceId = INDEX_NONE;
		GTracked.Reset();
		GClientWorld.Reset();
		GCorrections.Reset();
		GResims.Reset();
		GCorrectedFrame = 0;
	}
}

void UCadenceModularTestSuite::DeclareTopology(FMTFEnvBuilder& Builder)
{
	// In-process MTF runs several world frames per engine frame; Cadence's reports have only been validated against real processes, so run in separate ones.
	Builder.RequireBackend(EMTFBackend::MultiProcess);

	// Cadence must be on before the worlds load, or replicated objects never get server-frame stamps.
	auto WithCadence = [](FMTFRoleSpec& Role) -> FMTFRoleSpec&
	{
		return Role.WithCVar(TEXT("cadence.Enable"), TEXT("1")).WithCVar(TEXT("cadence.FrameModel"), TEXT("1"))
			.WithCVar(TEXT("cadence.Debug.Reports"), TEXT("1"));
	};
	WithCadence(Builder.RequireServer().WithMap(UE::MTF::E2E::GetFrameworkDefaultMap()).WithGameMode(UE::MTF::E2E::GetFrameworkDefaultGameMode()));
	WithCadence(Builder.RequireClient().WithMap(UE::MTF::E2E::GetFrameworkDefaultMap()));
}

TSubclassOf<UModularTestSuite> UCadenceModularTest_Reports::GetTestSuite_Implementation() const
{
	return UCadenceModularTestSuite::StaticClass();
}

void UCadenceModularTest_Reports::RunTest_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	TEST_REQUIRE_TRUE(TEXT("A server and a client"), Server != nullptr && Client != nullptr);

	Server->RunInline(MTF_OP(TEXT("SetCadenceCVarsOnServer")), [](UWorld*) { UE::Cadence::ModularTests::Private::SetCadenceCVars(); });
	Client->RunInline(MTF_OP(TEXT("SetCadenceCVarsOnClient")), [](UWorld*) { UE::Cadence::ModularTests::Private::SetCadenceCVars(); });

	const bool bServerActive = Env->TickUntilInline(Server, MTF_OP(TEXT("CadenceActiveOnServer")),
		[](UWorld* World) -> bool { return UE::Cadence::ModularTests::Private::IsCadenceActive(World); });
	TEST_REQUIRE_TRUE(TEXT("Cadence engaged on the server"), bServerActive);
	const bool bClientActive = Env->TickUntilInline(Client, MTF_OP(TEXT("CadenceActiveOnClient")),
		[](UWorld* World) -> bool { return UE::Cadence::ModularTests::Private::IsCadenceActive(World); });
	TEST_REQUIRE_TRUE(TEXT("Cadence engaged on the client"), bClientActive);

	const bool bTracked = Client->RunInline(MTF_OP(TEXT("TrackActorAndListen")), [](UWorld* World) -> bool
	{
		using namespace UE::Cadence::ModularTests::Private;
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
		AActor* Actor = World->SpawnActor<AActor>();
		if (StateCache == nullptr || Actor == nullptr)
		{
			return false;
		}
		USceneComponent* Root = NewObject<USceneComponent>(Actor, TEXT("Root"));
		Actor->SetRootComponent(Root);
		Root->RegisterComponent();
		Actor->SetActorLocation(FVector(100.0, 0.0, 50.0));
		GTrackedSourceId = StateCache->RegisterActorSource(Actor);
		if (GTrackedSourceId == INDEX_NONE)
		{
			Actor->Destroy();
			return false;
		}
		GClientWorld = World;
		GTracked = Actor;
		GCorrectionHandle = UE::Cadence::Reports::OnCorrection().AddLambda([](const FCadenceCorrectionReport& Report)
		{
			if (Report.World == GClientWorld.Get())
			{
				GCorrections.Add(Report);
			}
		});
		GResimHandle = UE::Cadence::Reports::OnResim().AddLambda([](const FCadenceResimReport& Report)
		{
			if (Report.World == GClientWorld.Get())
			{
				GResims.Add(Report);
			}
		});
		return true;
	});
	TEST_REQUIRE_TRUE(TEXT("The client tracks an actor and listens for reports"), bTracked);

	// The state cache needs some frames of the tracked actor before a server state can map onto one of them.
	Client->RunInline(MTF_OP(TEXT("NoteTrackedFrame")), [](UWorld* World) { UE::Cadence::ModularTests::Private::GTrackedAtFrame = UCadenceSubsystem::GetCadenceFrameNumber(World); });
	const bool bCached = Env->TickUntilInline(Client, MTF_OP(TEXT("TenFramesTracked")),
		[](UWorld* World) -> bool { return UCadenceSubsystem::GetCadenceFrameNumber(World) >= UE::Cadence::ModularTests::Private::GTrackedAtFrame + 10; });
	TEST_REQUIRE_TRUE(TEXT("Ten Cadence frames passed with the actor tracked"), bCached);

	const bool bStamped = Env->TickUntilInline(Client, MTF_OP(TEXT("ServerStampOnClient")), [](UWorld* World) -> bool
	{
		uint64 LocalFrame = 0;
		int32 ServerFrame = 0;
		return UE::Cadence::ModularTests::Private::FindStampedFrame(World, LocalFrame, ServerFrame);
	});
	TEST_REQUIRE_TRUE(TEXT("The client has frames stamped with the server's frame"), bStamped);

	const bool bFed = Client->RunInline(MTF_OP(TEXT("FeedServerStateOffBy200cm")), [](UWorld* World) -> bool
	{
		using namespace UE::Cadence::ModularTests::Private;
		UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
		AActor* Actor = GTracked.Get();
		uint64 LocalFrame = 0;
		int32 ServerFrame = 0;
		if (StateCache == nullptr || Actor == nullptr || !FindStampedFrame(World, LocalFrame, ServerFrame))
		{
			return false;
		}
		GCorrectedFrame = LocalFrame;
		StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Actor->GetActorLocation() + FVector(200.0, 0.0, 0.0), Actor->GetActorQuat(), nullptr, nullptr, nullptr, nullptr);
		return true;
	});
	TEST_REQUIRE_TRUE(TEXT("Fed the client a server state 200 cm off"), bFed);

	const bool bResimmed = Env->TickUntilInline(Client, MTF_OP(TEXT("ResimAtCorrectedFrame")),
		[](UWorld*) -> bool { return UE::Cadence::ModularTests::Private::CountResimsAtCorrectedFrame() > 0; });

	const FCadenceModularTestReports Reports = Client->RunInline(MTF_OP(TEXT("ReadReports")), [](UWorld*) -> FCadenceModularTestReports
	{
		using namespace UE::Cadence::ModularTests::Private;
		FCadenceModularTestReports Result;
		Result.Corrections = GCorrections.Num();
		Result.Resims = GResims.Num();
		Result.ResimsAtCorrectedFrame = CountResimsAtCorrectedFrame();
		if (GCorrections.Num() > 0)
		{
			Result.PosErrCm = GCorrections.Last().PosErrCm;
			Result.bAboveThreshold = GCorrections.Last().bAboveThreshold;
		}
		return Result;
	});
	TEST_ASSERT_TRUE(TEXT("At least one correction reported"), Reports.Corrections >= 1);
	TEST_ASSERT_TRUE(TEXT("About 200 cm of position error"), FMath::IsNearlyEqual(Reports.PosErrCm, 200.0, 1.0));
	TEST_ASSERT_TRUE(TEXT("Above the state cache's thresholds"), Reports.bAboveThreshold);
	TEST_ASSERT_TRUE(*FString::Printf(TEXT("The correction caused a resim from the corrected frame (resims reported: %d)"), Reports.Resims), bResimmed && Reports.ResimsAtCorrectedFrame >= 1);

	// Kept-warm workers run later suites: the cvars must go back to their values and priorities, or a lower-priority role override can't apply.
	Client->RunInline(MTF_OP(TEXT("StopListeningBeforeRestore")), [](UWorld*) { UE::Cadence::ModularTests::Private::StopListening(); });
	const FString ClientLeftovers = Client->RunInline(MTF_OP(TEXT("RestoreCadenceCVarsOnClientAndCheck")),
		[](UWorld*) -> FString { return UE::Cadence::ModularTests::Private::RestoreCadenceCVarsAndCheck(); });
	TEST_ASSERT_TRUE(*FString::Printf(TEXT("The client's cvars are back to their values and priorities (not back: %s)"), *ClientLeftovers), ClientLeftovers.IsEmpty());
	const FString ServerLeftovers = Server->RunInline(MTF_OP(TEXT("RestoreCadenceCVarsOnServerAndCheck")),
		[](UWorld*) -> FString { return UE::Cadence::ModularTests::Private::RestoreCadenceCVarsAndCheck(); });
	TEST_ASSERT_TRUE(*FString::Printf(TEXT("The server's cvars are back to their values and priorities (not back: %s)"), *ServerLeftovers), ServerLeftovers.IsEmpty());
}

void UCadenceModularTest_Reports::Teardown_E2E_Implementation(UMTFEnv* Env, UMTFServerRole* Server, UMTFClientRole* Client)
{
	if (Client != nullptr)
	{
		Client->RunInline(MTF_OP(TEXT("StopListening")), [](UWorld*) { UE::Cadence::ModularTests::Private::StopListening(); });
		Client->RunInline(MTF_OP(TEXT("RestoreCadenceCVarsOnClient")), [](UWorld*) { UE::Cadence::ModularTests::Private::RestoreCadenceCVars(); });
	}
	if (Server != nullptr)
	{
		Server->RunInline(MTF_OP(TEXT("RestoreCadenceCVarsOnServer")), [](UWorld*) { UE::Cadence::ModularTests::Private::RestoreCadenceCVars(); });
	}
}
