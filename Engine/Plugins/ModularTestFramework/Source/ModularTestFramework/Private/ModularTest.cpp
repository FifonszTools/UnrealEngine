// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ModularTest.h"

#include "Algo/Transform.h"
#include "E2E/MTFE2EWarmPool.h"
#include "E2E/MTFEnv.h"
#include "E2E/MTFWorkerEndpoint.h"
#include "E2E/MTFWorkerEmulationArgs.h"
#include "Engine/World.h"
#include "HAL/CriticalSection.h"
#include "IModularTestResolver.h"
#include "MTFAutomationShim.h"
#include "MTFPluginMountGameFeatureObserver.h"
#include "ModularTestLiveEvents.h"
#include "ModularTestSuite.h"
#include "ModularTestLog.h"
#include "Misc/App.h"
#include "Misc/AutomationEvent.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Guid.h"
#include "Misc/Parse.h"
#include "Modules/ModuleManager.h"
#include "UObject/UObjectGlobals.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ModularTest)

FModularTestFrameworkModule::FModularTestFrameworkModule() = default;
FModularTestFrameworkModule::~FModularTestFrameworkModule() = default;

TUniquePtr<UE::MTF::E2E::FMTFE2EWarmPool> FModularTestFrameworkModule::Pool;

UE::MTF::E2E::FMTFE2EWarmPool* FModularTestFrameworkModule::GetPool()
{
	return Pool.Get();
}

UE::MTF::E2E::FMTFE2EWarmPool* FModularTestFrameworkModule::EnsurePool()
{
	if (!Pool.IsValid())
	{
		Pool = MakeUnique<UE::MTF::E2E::FMTFE2EWarmPool>();

		// Module unload does not reliably reach Pool.Reset on the one-shot exit path; reap workers before engine teardown begins.
		static bool bPreExitReapRegistered = false;
		if (!bPreExitReapRegistered)
		{
			bPreExitReapRegistered = true;

			FCoreDelegates::OnEnginePreExit.AddLambda([]()
			{
				if (UE::MTF::E2E::FMTFE2EWarmPool* ActivePool = FModularTestFrameworkModule::GetPool())
				{
					ActivePool->ShutdownAll();
				}
			});
		}
	}

	return Pool.Get();
}

void FModularTestFrameworkModule::StartupModule()
{
#if WITH_MODULAR_TEST_RUNNER
	// Dormant bootstrap doorbell: register regardless of -ModularTest.Run / -MTF.E2EWorker so a process placed in a controller's session can be claimed and configured on demand. StartBootstrapListener self-gates on !IsStandalone and on messaging being up.
	FCoreDelegates::GetOnPostEngineInit().AddLambda([]()
	{
		FMTFWorkerEndpoint::StartBootstrapListener();

		// Engine init has applied the user's frame rate limit over a launch-line t.MaxFPS; no-op unless this is a client worker with a cap.
		UE::MTF::E2E::ApplyClientWorkerFrameCap();
	});

	// A worker process arms the doorbell but never creates the pool, so tear it down on its own pre-exit, not the pool's.
	FCoreDelegates::OnEnginePreExit.AddLambda([]()
	{
		FMTFWorkerEndpoint::StopBootstrapListener();
		UMTFPluginMountGameFeatureObserver::Shutdown();
	});

	FString IgnoredRunFilter;
	const bool bTestRunRequested = FParse::Value(FCommandLine::Get(), TEXT("-ModularTest.Run="), IgnoredRunFilter)
		|| FParse::Param(FCommandLine::Get(), TEXT("ModularTest.RunAll"));
	FString IgnoredWorkerGuid;
	const bool bIsWorker = FParse::Value(FCommandLine::Get(), TEXT("MTF.E2EWorker="), IgnoredWorkerGuid);
	const bool bPrewarmRequested = bTestRunRequested || (!bIsWorker && FParse::Param(FCommandLine::Get(), TEXT("ModularTest.PrewarmOnStartup")));

	// A launched worker builds the endpoint from the cmdline; a doorbell-woken session process builds it on wake. Both need the post-travel world refresh + bConfigured flip, so register for either - StartIfRequested no-ops until the endpoint exists.
	if (bIsWorker || !FApp::IsStandalone())
	{
		// Fires post-Browse + InitListen, so server has its bound port. Idempotent across travels.
		FCoreUObjectDelegates::PostLoadMapWithWorld.AddLambda([](UWorld* World)
		{
			if (World == nullptr)
			{
				return;
			}
			FMTFWorkerEndpoint::StartIfRequested(World);
		});
	}

	if (!bPrewarmRequested && !bIsWorker)
	{
		return;
	}

	UE_LOGF(LogModularTest, Log, "StartupModule cmdline='%ls'", FCommandLine::Get());

	const bool bMultiProcess = UMTFEnv::GetRequestedBackend() == EMTFBackend::MultiProcess;
	const bool bPrewarmPoolDisabled = FParse::Param(FCommandLine::Get(), TEXT("MTF.E2E.DisablePrewarmPool"));
	if (bMultiProcess && bPrewarmRequested && !bPrewarmPoolDisabled)
	{
		EnsurePool()->KickPreSpawn();
	}
#endif
}

void FModularTestFrameworkModule::ShutdownModule()
{
#if WITH_MODULAR_TEST_RUNNER
	FMTFWorkerEndpoint::StopBootstrapListener();
	FMTFWorkerEndpoint::Shutdown();
	Pool.Reset();
#endif

	UMTFPluginMountGameFeatureObserver::Shutdown();
	FModularTestLiveEvents::Shutdown();
}

IMPLEMENT_MODULE(FModularTestFrameworkModule, ModularTestFramework)
DEFINE_LOG_CATEGORY(LogModularTest);

namespace UE::MTF
{
	static FCriticalSection GActiveCompanionsLock;
	static TMap<FModularTestUnresolvedPluginRef, TSharedRef<IModularTestResolvedPluginHandle>> GActiveCompanions;

	void SetActiveTestCompanionPlugins(TMap<FModularTestUnresolvedPluginRef, TSharedRef<IModularTestResolvedPluginHandle>> Plugins)
	{
		FScopeLock Lock(&GActiveCompanionsLock);
		GActiveCompanions = MoveTemp(Plugins);
	}

	void AddActiveTestCompanionPlugins(const TMap<FModularTestUnresolvedPluginRef, TSharedRef<IModularTestResolvedPluginHandle>>& Plugins)
	{
		FScopeLock Lock(&GActiveCompanionsLock);
		GActiveCompanions.Append(Plugins);
	}

	void ClearActiveTestCompanionPlugins()
	{
		FScopeLock Lock(&GActiveCompanionsLock);
		GActiveCompanions.Reset();
	}

	TArray<FModularTestUnresolvedPluginRef> GetActiveTestCompanionPlugins()
	{
		FScopeLock Lock(&GActiveCompanionsLock);
		return GetUnresolvedPluginNames(GActiveCompanions);
	}

	TMap<FModularTestUnresolvedPluginRef, TSharedRef<IModularTestResolvedPluginHandle>> GetActiveTestCompanionPluginHandles()
	{
		FScopeLock Lock(&GActiveCompanionsLock);
		return GActiveCompanions;
	}

	TArray<FModularTestUnresolvedPluginRef> GetUnresolvedPluginNames(const TMap<FModularTestUnresolvedPluginRef, TSharedRef<IModularTestResolvedPluginHandle>>& Plugins)
	{
		TArray<FModularTestUnresolvedPluginRef> UnresolvedPluginNames;
		Plugins.GenerateKeyArray(UnresolvedPluginNames);
		return UnresolvedPluginNames;
	}

	TArray<FString> GetResolvedPluginNames(const TMap<FModularTestUnresolvedPluginRef, TSharedRef<IModularTestResolvedPluginHandle>>& Plugins)
	{
		TArray<FString> ResolvedPluginNames;
		Algo::Transform(Plugins, ResolvedPluginNames, [](const TTuple<FModularTestUnresolvedPluginRef, TSharedRef<IModularTestResolvedPluginHandle>>& ResolvedPluginPair) { return ResolvedPluginPair.Value->GetResolvedName(); });
		return ResolvedPluginNames;
	}
}

TSubclassOf<UModularTestSuite> UModularTest::GetTestSuite_Implementation() const
{
	return UDefaultModularTestSuite::StaticClass();
}

bool UModularTest::ShouldFailOnIgnoreListedErrors_Implementation() const
{
	const TSubclassOf<UModularTestSuite> SuiteClass = GetTestSuite();
	if (!SuiteClass)
	{
		return true;
	}

	const UModularTestSuite* SuiteDefault = SuiteClass.GetDefaultObject();
	return SuiteDefault ? SuiteDefault->ShouldFailOnIgnoreListedErrors() : true;
}

bool UModularTest::ShouldSkip_Implementation(FString& OutReason) const
{
	return false;
}

FText UModularTest::GetDisplayName_Implementation() const
{
	if (!ParameterName.IsNone())
	{
		return FText::FromString(FString::Printf(TEXT("%ls/%ls"), *GetClass()->GetName(), *ParameterName.ToString()));
	}
	return FText::FromString(GetClass()->GetName());
}

void UModularTest::Setup_Implementation(UModularTestSuite* Suite)
{
}

bool UModularTest::IsSetupComplete_Implementation()
{
	return PumpLatentCommands();
}

void UModularTest::RunTest_Implementation(UModularTestSuite* Suite)
{
}

bool UModularTest::IsTestComplete_Implementation()
{
	return PumpLatentCommands();
}

void UModularTest::Teardown_Implementation(UModularTestSuite* Suite)
{
}

bool UModularTest::IsTeardownComplete_Implementation()
{
	return PumpLatentCommands();
}

float UModularTest::GetPhaseTimeout_Implementation() const
{
	return 30.0f;
}

FString UModularTest::GetTags_Implementation() const
{
	return FString();
}

EMTFTestContext UModularTest::GetRequiredContext_Implementation() const
{
	return EMTFTestContext::None;
}

bool UModularTest::ShouldRunByDefault_Implementation() const
{
	return true;
}

TArray<FName> UModularTest::GetParameterNames_Implementation() const
{
	return {};
}

void UModularTest::SetParameterName(FName InName)
{
	ParameterName = InName;
}

FName UModularTest::GetParameterName() const
{
	return ParameterName;
}

bool UModularTest::HasErrors() const
{
#if WITH_MODULAR_TEST_RUNNER
	return Shim->HasAnyErrors();
#else
	return false;
#endif
}

bool UModularTest::HasFatalFailure() const
{
	return bFatalFailure;
}

bool UModularTest::IsExpectedFailure() const
{
	return bExpectedFailure;
}

const FString& UModularTest::GetExpectedFailureReason() const
{
	return ExpectedFailureReason;
}

bool UModularTest::IsSkipRequested() const
{
	return bSkipRequested;
}

const FString& UModularTest::GetSkipReason() const
{
	return SkipReason;
}

void UModularTest::SetPluginName(const FString& InPluginName)
{
	PluginName = InPluginName;
}

const FString& UModularTest::GetPluginName() const
{
	return PluginName;
}

void UModularTest::PostInitProperties()
{
	Super::PostInitProperties();
#if WITH_MODULAR_TEST_RUNNER
	const FString AnonName = FString::Printf(TEXT("__MTF_Anon_%ls"), *FGuid::NewGuid().ToString(EGuidFormats::Short));
	Shim = MakeUnique<FMTFAutomationShim>(AnonName, EAutomationTestFlags::None);
#endif
}

void UModularTest::AddError(const FString& Message)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->ReportError(Message);
#endif
}

void UModularTest::AddWarning(const FString& Message)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->ReportWarning(Message);
#endif
}

void UModularTest::AddMessage(const FString& Message)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->ReportInfo(Message);
#endif
}

void UModularTest::AddInfo(const FString& Message)
{
	AddMessage(Message);
}

void UModularTest::AddEntry(const FAutomationExecutionEntry& Entry)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->ReportEntry(Entry);
#endif
}

void UModularTest::AddCapturedRecord(const FString& MatchText, const FString& RecordText, bool bAsError)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->ReportCapturedRecord(MatchText, RecordText, bAsError);
#endif
}

void UModularTest::AddExpectedError(const FString& Pattern, int32 Occurrences)
{
#if WITH_MODULAR_TEST_RUNNER
	// FAutomationTestBase::AddExpectedError shares our occurrence semantics verbatim:
	// >0 = exact count, 0 = at least once, <0 = silently ignore.
	Shim->AddExpectedError(Pattern, EAutomationExpectedErrorFlags::Contains, Occurrences);
	Shim->MirrorExpectedError(Pattern, EAutomationExpectedErrorFlags::Contains, Occurrences);
#endif
}

void UModularTest::AddExpectedError(const FString& Pattern, EAutomationExpectedErrorFlags::MatchType MatchType, int32 Occurrences, bool bIsRegex)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->AddExpectedError(Pattern, MatchType, Occurrences, bIsRegex);
	Shim->MirrorExpectedError(Pattern, MatchType, Occurrences, bIsRegex);
#endif
}

void UModularTest::AddExpectedMessage(const FString& Pattern, ELogVerbosity::Type Verbosity, EAutomationExpectedMessageFlags::MatchType MatchType, int32 Occurrences, bool bIsRegex)
{
	if (Verbosity != ELogVerbosity::Error && Verbosity != ELogVerbosity::Warning && Verbosity != ELogVerbosity::All)
	{
		AddError(FString::Printf(TEXT("AddExpectedMessage('%s'): the log capture only sees Warning and Error records, so a %s expectation can never be met"), *Pattern, ToString(Verbosity)));
		return;
	}

#if WITH_MODULAR_TEST_RUNNER
	Shim->AddExpectedMessage(Pattern, Verbosity, MatchType, Occurrences, bIsRegex);
	Shim->MirrorExpectedMessage(Pattern, Verbosity, MatchType, Occurrences, bIsRegex);
#endif
}

void UModularTest::AddExpectedMessage(const FString& Pattern, EAutomationExpectedMessageFlags::MatchType MatchType, int32 Occurrences, bool bIsRegex)
{
	AddExpectedMessage(Pattern, ELogVerbosity::All, MatchType, Occurrences, bIsRegex);
}

bool UModularTest::IsExpectedErrorMessage(const FString& Message) const
{
#if WITH_MODULAR_TEST_RUNNER
	return Shim->IsExpectedErrorThreadSafe(Message);
#else
	return false;
#endif
}

bool UModularTest::HasUnexpectedErrors()
{
#if WITH_MODULAR_TEST_RUNNER
	// FAutomation's AddError drops matched errors at add time. Any remaining recorded error is unexpected.
	return Shim->HasAnyErrors();
#else
	return false;
#endif
}

bool UModularTest::HasMetExpectedErrors()
{
#if WITH_MODULAR_TEST_RUNNER
	// AddExpectedError stores patterns at Warning verbosity; querying with Error skips them.
	return Shim->HasMetExpectedMessages(ELogVerbosity::Warning);
#else
	return true;
#endif
}

void UModularTest::AssertTrue(const FString& What, bool Condition)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestTrue(What, Condition);
#endif
}

void UModularTest::AssertFalse(const FString& What, bool Condition)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestFalse(What, Condition);
#endif
}

void UModularTest::AssertIsValid(const FString& What, const UObject* Object)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestTrue(What, IsValid(Object));
#endif
}

void UModularTest::AssertEqual_Int(const FString& What, int32 Actual, int32 Expected)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestEqual(What, Actual, Expected);
#endif
}

void UModularTest::AssertEqual_Float(const FString& What, float Actual, float Expected, float Tolerance)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestEqual(What, Actual, Expected, Tolerance);
#endif
}

void UModularTest::AssertEqual_Name(const FString& What, FName Actual, FName Expected)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestEqual(What, Actual, Expected);
#endif
}

void UModularTest::AssertEqual_String(const FString& What, const FString& Actual, const FString& Expected)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestEqual(What, Actual, Expected);
#endif
}

void UModularTest::AssertNull(const FString& What, const UObject* Object)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestNull(What, Object);
#endif
}

void UModularTest::RequireTrue(const FString& What, bool Condition)
{
#if WITH_MODULAR_TEST_RUNNER
	if (!Shim->TestTrue(What, Condition))
	{
		bFatalFailure = true;
	}
#endif
}

void UModularTest::RequireFalse(const FString& What, bool Condition)
{
#if WITH_MODULAR_TEST_RUNNER
	if (!Shim->TestFalse(What, Condition))
	{
		bFatalFailure = true;
	}
#endif
}

void UModularTest::RequireIsValid(const FString& What, const UObject* Object)
{
#if WITH_MODULAR_TEST_RUNNER
	if (!Shim->TestTrue(What, IsValid(Object)))
	{
		bFatalFailure = true;
	}
#endif
}

void UModularTest::RequireEqual_Int(const FString& What, int32 Actual, int32 Expected)
{
#if WITH_MODULAR_TEST_RUNNER
	if (!Shim->TestEqual(What, Actual, Expected))
	{
		bFatalFailure = true;
	}
#endif
}

void UModularTest::RequireEqual_Name(const FString& What, FName Actual, FName Expected)
{
#if WITH_MODULAR_TEST_RUNNER
	if (!Shim->TestEqual(What, Actual, Expected))
	{
		bFatalFailure = true;
	}
#endif
}

void UModularTest::RequireEqual_String(const FString& What, const FString& Actual, const FString& Expected)
{
#if WITH_MODULAR_TEST_RUNNER
	if (!Shim->TestEqual(What, Actual, Expected))
	{
		bFatalFailure = true;
	}
#endif
}

void UModularTest::AssertGreaterThan_Int(const FString& What, int32 Actual, int32 Threshold)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestGreaterThan(What, Actual, Threshold);
#endif
}

void UModularTest::AssertLessThan_Int(const FString& What, int32 Actual, int32 Threshold)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestLessThan(What, Actual, Threshold);
#endif
}

void UModularTest::AssertGreaterThan_Float(const FString& What, float Actual, float Threshold, float Tolerance)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestGreaterThan(What, Actual, Threshold, Tolerance);
#endif
}

void UModularTest::AssertLessThan_Float(const FString& What, float Actual, float Threshold, float Tolerance)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->TestLessThan(What, Actual, Threshold, Tolerance);
#endif
}

void UModularTest::RequireNull(const FString& What, const UObject* Object)
{
#if WITH_MODULAR_TEST_RUNNER
	if (!Shim->TestNull(What, Object))
	{
		bFatalFailure = true;
	}
#endif
}

void UModularTest::RequireEqual_Float(const FString& What, float Actual, float Expected, float Tolerance)
{
#if WITH_MODULAR_TEST_RUNNER
	if (!Shim->TestEqual(What, Actual, Expected, Tolerance))
	{
		bFatalFailure = true;
	}
#endif
}

bool UModularTest::TestTrue(const FString& What, bool Value)
{
#if WITH_MODULAR_TEST_RUNNER
	return Shim->TestTrue(What, Value);
#else
	return Value;
#endif
}

bool UModularTest::TestFalse(const FString& What, bool Value)
{
#if WITH_MODULAR_TEST_RUNNER
	return Shim->TestFalse(What, Value);
#else
	return !Value;
#endif
}

FAutomationTestBase* UModularTest::GetAutomationBase() const
{
#if WITH_MODULAR_TEST_RUNNER
	return Shim.Get();
#else
	return nullptr;
#endif
}

#if WITH_MODULAR_TEST_RUNNER
UModularTest::operator FAutomationTestBase&()
{
	return *Shim;
}
#endif

void UModularTest::AddCommand(IAutomationLatentCommand* Command)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->AddCommand(Command);
#else
	delete Command;
#endif
}

bool UModularTest::EnumerateRowPaths(TArray<FString>& OutRowPaths)
{
	return false;
}

bool UModularTest::UsesOwnTestPaths() const
{
	return false;
}

void UModularTest::RunRow(const FString& RowPath, UModularTestSuite* Suite)
{
	RunTest(Suite);
}

bool UModularTest::IsJudgedByEngine() const
{
	return false;
}

bool UModularTest::ConsumeEngineBeganRow()
{
	return false;
}

FString UModularTest::GetControllerTestName(const FString& RowPath) const
{
	return RowPath;
}

EAutomationTestFlags UModularTest::GetRowFlags(const FString& RowPath) const
{
	return UE::MTF::MakeFullFlags(GetRequiredContext());
}

void UModularTest::AbandonRow()
{
}

bool UModularTest::HasQueuedLatentCommands() const
{
#if WITH_MODULAR_TEST_RUNNER
	return !FAutomationTestFramework::Get().IsLatentCommandQueueEmpty();
#else
	return false;
#endif
}

bool UModularTest::PumpLatentCommands()
{
#if WITH_MODULAR_TEST_RUNNER
	// The engine queue is shared, but AutomationWorker stands down while an executor runs a test, so this is its only pump.
	FAutomationTestFramework& Framework = FAutomationTestFramework::Get();

	if (Framework.IsLatentCommandQueueEmpty())
	{
		return true;
	}

	Framework.ExecuteLatentCommands();

	// A fatal failure inside a command drops whatever is still queued once this step returns.
	if (HasFatalFailure())
	{
		Framework.DequeueAllCommands();
	}

	return Framework.IsLatentCommandQueueEmpty();
#else
	return true;
#endif
}

const FAutomationTestExecutionInfo& UModularTest::GetExecutionInfo() const
{
#if WITH_MODULAR_TEST_RUNNER
	return Shim->GetExecutionInfoRef();
#else
	static const FAutomationTestExecutionInfo Empty;
	return Empty;
#endif
}

void UModularTest::ClearDiagnostics()
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->ClearReported();
#endif
	bFatalFailure = false;
	bExpectedFailure = false;
	ExpectedFailureReason.Empty();
	bSkipRequested = false;
	SkipReason.Empty();
}

void UModularTest::MarkExpectedFailure(const FString& Reason)
{
	bExpectedFailure = true;
	ExpectedFailureReason = Reason;
	UE_LOGF(LogModularTest, Display, "[%ls] XFAIL: %ls", *GetDisplayName().ToString(), *Reason);
}

void UModularTest::MarkSkipped(const FString& Reason)
{
	bSkipRequested = true;
	SkipReason = Reason;
	UE_LOGF(LogModularTest, Display, "[%ls] SKIP requested: %ls", *GetDisplayName().ToString(), *Reason);
}

void UModularTest::AddTelemetryData(const FString& DataPoint, double Measurement, const FString& Context)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->AddTelemetryData(DataPoint, Measurement, Context);
#endif
}

void UModularTest::AddAnalyticsItem(const FString& Item)
{
#if WITH_MODULAR_TEST_RUNNER
	Shim->AddAnalyticsItem(Item);
#endif
}

namespace UE::MTF::Private
{
	namespace
	{
		thread_local UModularTest* GActiveTest = nullptr;
	}

	UModularTest* GetActiveMTFTest()
	{
		return GActiveTest;
	}

	FMTFCurrentTestScope::FMTFCurrentTestScope(UModularTest* InTest)
		: Test(InTest)
		, Prev(GActiveTest)
	{
		GActiveTest = InTest;
	}

	FMTFCurrentTestScope::~FMTFCurrentTestScope()
	{
		checkf(GActiveTest == Test, TEXT("FMTFCurrentTestScope LIFO violation: GActiveTest was clobbered out of order (nested scope constructed before this one's dtor ran)."));

		GActiveTest = Prev;
	}
}

namespace UE::MTF
{
	static TOptional<FString> GRunArgsOverride;

	void SetRunArgsOverride(TOptional<FString> Override)
	{
		check(IsInGameThread());

		GRunArgsOverride = MoveTemp(Override);
	}

	FString GetRunArgs()
	{
		if (!GRunArgsOverride.IsSet())
		{
			return FCommandLine::Get();
		}

		return FString::Printf(TEXT("%ls %ls"), *GRunArgsOverride.GetValue(), FCommandLine::Get());
	}

	bool GetRunArg(const TCHAR* Key, FString& OutValue)
	{
		// Parsed apart from the command line, so an empty run value doesn't read the command line's first token
		if (GRunArgsOverride.IsSet() && FParse::Value(*GRunArgsOverride.GetValue(), Key, OutValue, /*bShouldStopOnSeparator=*/ false))
		{
			return true;
		}

		return FParse::Value(FCommandLine::Get(), Key, OutValue, /*bShouldStopOnSeparator=*/ false);
	}
}

void UModularTest::SetResultProperty(const FString& Key, const FString& Value)
{
	check(IsInGameThread());

	ResultProperties.Set(Key, Value);
}

const UE::MTF::FMTFResultProperties& UModularTest::GetResultProperties() const
{
	return ResultProperties;
}

namespace UE::MTF
{
	bool SetRunningTestProperty(const FString& Key, const FString& Value)
	{
		UModularTest* const RunningTest = Private::GetActiveMTFTest();
		if (RunningTest == nullptr)
		{
			return false;
		}

		RunningTest->SetResultProperty(Key, Value);
		return true;
	}
}

void UModularTest::ClearResultProperties()
{
	ResultProperties.Reset();
}
