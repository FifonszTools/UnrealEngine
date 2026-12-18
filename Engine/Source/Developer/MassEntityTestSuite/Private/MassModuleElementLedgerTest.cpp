// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Async/Async.h"
#include "Async/TaskGraphInterfaces.h"
#include "Engine/World.h"
#include "Engine/DeveloperSettings.h"
#include "Mass/EntityManager.h"
#include "Mass/ModuleElementLedger.h"
#include "ModuleElementLedgerImpl.h"
#include "Mass/ObserverManager.h"
#include "Mass/Processor.h"
#include "Mass/TestableEnsures.h"
#include "HAL/IConsoleManager.h"
#include "MassEntityTestTypes.h"
#include "MassProcessingPhaseManager.h"
#include "MassEntitySubsystem.h"
#include "MassSubsystemBase.h"
#include "Mass/TypeManager.h"
#include "MassEntitySettings.h"
#include "MassLateLoadTestUtils.h"
#include "MassSettings.h"
#include "MassSystem.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "MassUnloadingTestUtils.h"
#include "Misc/AutomationTest.h"
#include "MockAI.h"
#include "Subsystems/Subsystem.h"
#include "UObject/UObjectHash.h"
#include "Modules/ModuleManager.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#include <atomic>

#define LOCTEXT_NAMESPACE "MassTest"

UE_DISABLE_OPTIMIZATION_SHIP

namespace FMassModuleElementLedgerTest
{

namespace MassLedger = UE::Mass::ModuleElementLedger;

namespace
{

	/**
	 * Premise guard for tests that broadcast a real, still-loaded package on the engine-global removal delegate:
	 * Mass is not the only subscriber (the subsystem-collection watcher drops USubsystems attributed to the
	 * package), and Mass's own TypeInvalidation participant dead-marks FMassSystem wrapper structs process-wide
	 * and irreversibly. A sacrificial package must therefore define neither; asserting it keeps the choice of
	 * package a checked premise instead of an unstated one. Fails for a null or empty package; the caller asserts
	 * loadedness separately for a distinguishable failure.
	 */
	bool IsPackageSafeToBroadcastUnloadFor(UPackage* Package)
	{
		if (Package == nullptr)
		{
			return false;
		}
		bool bSafe = true;
		bool bSawAnyObject = false;
		ForEachObjectWithPackage(Package, [&bSafe, &bSawAnyObject](UObject* Object)
		{
			bSawAnyObject = true;
			if (const UClass* Class = Cast<UClass>(Object))
			{
				bSafe = (Class->IsChildOf(USubsystem::StaticClass()) == false);
			}
			else if (const UScriptStruct* Struct = Cast<UScriptStruct>(Object))
			{
				bSafe = (Struct->IsChildOf(FMassSystem::StaticStruct()) == false);
			}
			return bSafe;
		}, EGetObjectsFlags::None);
		return bSafe && bSawAnyObject;
	}

	/**
	 * The bound on the fodder module's exemption from IsPackageSafeToBroadcastUnloadFor: its unload simulations
	 * run on the live global delegate because dead-marking its types is their purpose, so instead of forbidding
	 * system types outright, this pins any USubsystem or FMassSystem wrapper the package defines to the sanctioned
	 * sacrificial pair - a stray addition to the module cannot ride the exemption into irreversible process-global
	 * dead-marking of something tests did not agree to sacrifice.
	 */
	bool FodderPackageSystemTypesAreSanctioned()
	{
		UPackage* Package = FindPackage(nullptr, UE::Mass::Test::UnloadingModule::ScriptPackagePath);
		if (Package == nullptr)
		{
			return false;
		}
		bool bAllSanctioned = true;
		// same rule as the guard above: a premise established by inspecting nothing is no premise
		bool bSawAnyObject = false;
		ForEachObjectWithPackage(Package, [&bAllSanctioned, &bSawAnyObject](UObject* Object)
		{
			bSawAnyObject = true;
			if (const UClass* Class = Cast<UClass>(Object))
			{
				if (Class->IsChildOf(USubsystem::StaticClass()))
				{
					bAllSanctioned &= (Class->GetFName() == FName(TEXT("MassUnloadingTestSubsystem")));
				}
			}
			else if (const UScriptStruct* Struct = Cast<UScriptStruct>(Object))
			{
				if (Struct->IsChildOf(FMassSystem::StaticStruct()))
				{
					bAllSanctioned &= (Struct->GetFName() == FName(TEXT("MassSystem_MassUnloadingTestSubsystem")));
				}
			}
			return bAllSanctioned;
		}, EGetObjectsFlags::None);
		return bAllSanctioned && bSawAnyObject;
	}
} // anonymous namespace

/**
 * Base for tests that fabricate script-named packages. TearDown renames each one out of /Script and garbage-marks
 * it, so the ledger's backfill (filtered on IsScriptPackage) and FindPackage-by-name stop seeing it even before a
 * collection runs - bounding the UPackage leak and the backfill's enumeration cost. It does not affect the
 * expected-message counts: CreateNeverRegisteredPackage's unique suffix already keeps every fabricated name
 * distinct for the life of the process, so a leaked package can never be the one a later test expects unseen.
 */
struct FLedgerFakePackageTestBase : FAITestBase
{
	TArray<TWeakObjectPtr<UPackage>> FabricatedPackages;

	/** Creates a package with a script-style name the ledger has never observed registering. */
	UPackage* CreateNeverRegisteredPackage(const TCHAR* BaseName)
	{
		static int32 UniqueSuffix = 0;
		const FString PackageName = FString::Printf(TEXT("%s_%d"), BaseName, UniqueSuffix++);
		UPackage* Package = CreatePackage(*PackageName);
		FabricatedPackages.Add(Package);
		return Package;
	}

	virtual void TearDown() override
	{
		for (const TWeakObjectPtr<UPackage>& WeakPackage : FabricatedPackages)
		{
			if (UPackage* Package = WeakPackage.Get())
			{
				const FString RetiredName = FString::Printf(TEXT("/MassLedgerRetired%s"), *Package->GetName().Replace(TEXT("/"), TEXT("_")));
				Package->Rename(*RetiredName, nullptr, REN_NonTransactional | REN_DontCreateRedirectors);
				Package->MarkAsGarbage();
			}
		}
		FabricatedPackages.Reset();
		FAITestBase::TearDown();
	}
};

/**
 * The ledger is expected to have observed every already-loaded script package: Mass modules end up both seen and
 * relevant, Mass-free modules end up seen but not relevant.
 */
struct FLedger_SeenSetAndProvenancePopulation : FAITestBase
{
	virtual bool InstantTest() override
	{
		const FName MassCorePackageName(TEXT("/Script/MassCore"));
		AITEST_TRUE("/Script/MassCore is expected to be in the ledger's seen set", MassLedger::HasSeenPackage(MassCorePackageName));
		AITEST_TRUE("/Script/MassCore defines UMassProcessor subclasses and the element hierarchy structs and is expected to be Mass-relevant"
			, MassLedger::IsPackageMassRelevant(MassCorePackageName));

		// MassEntity's Mass-relevant types all live in MassCore now, so the module is only expected to be observed
		const FName MassEntityPackageName(TEXT("/Script/MassEntity"));
		AITEST_TRUE("/Script/MassEntity is expected to be in the ledger's seen set", MassLedger::HasSeenPackage(MassEntityPackageName));

		const FName TestSuitePackageName(TEXT("/Script/MassEntityTestSuite"));
		AITEST_TRUE("/Script/MassEntityTestSuite is expected to be in the ledger's seen set", MassLedger::HasSeenPackage(TestSuitePackageName));
		AITEST_TRUE("/Script/MassEntityTestSuite defines test processors and fragments and is expected to be Mass-relevant"
			, MassLedger::IsPackageMassRelevant(TestSuitePackageName));

		const FName InputCorePackageName(TEXT("/Script/InputCore"));
		AITEST_TRUE("/Script/InputCore is expected to be in the ledger's seen set", MassLedger::HasSeenPackage(InputCorePackageName));
		AITEST_FALSE("/Script/InputCore defines no Mass types and is expected to not be Mass-relevant"
			, MassLedger::IsPackageMassRelevant(InputCorePackageName));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_SeenSetAndProvenancePopulation, "System.Mass.ModuleElementLedger.SeenSetAndProvenancePopulation");

/** Unloading a package the ledger has seen and that defines no Mass types is expected to skip the sweep entirely. */
struct FLedger_EarlyOutOnSeenMassFreePackage : FAITestBase
{
	virtual bool InstantTest() override
	{
		UPackage* InputCorePackage = FindPackage(nullptr, TEXT("/Script/InputCore"));
		AITEST_NOT_NULL("/Script/InputCore package is expected to be loaded", InputCorePackage);
		AITEST_TRUE("The sacrificial package must define no USubsystem and no FMassSystem wrapper (see IsPackageSafeToBroadcastUnloadFor)"
			, IsPackageSafeToBroadcastUnloadFor(InputCorePackage));
		AITEST_TRUE("/Script/InputCore is expected to be in the ledger's seen set", MassLedger::HasSeenPackage(InputCorePackage->GetFName()));
		AITEST_FALSE("/Script/InputCore is expected to not be Mass-relevant", MassLedger::IsPackageMassRelevant(InputCorePackage->GetFName()));

		int32 InvocationCount = 0;
		UE::Mass::FModuleUnloadParticipantHandle Handle = MassLedger::RegisterUnloadParticipant(
			[&InvocationCount](const UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&)
			{
				++InvocationCount;
			}
			, TEXT("LedgerTestParticipant"));
		AITEST_TRUE("Participant registration is expected to succeed", Handle.IsValid());

		UPackage* Packages[] = { InputCorePackage };
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(Packages);

		MassLedger::UnregisterUnloadParticipant(Handle);

		AITEST_EQUAL("The sweep is expected to be skipped for a seen, Mass-free package", InvocationCount, 0);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_EarlyOutOnSeenMassFreePackage, "System.Mass.ModuleElementLedger.EarlyOutOnSeenMassFreePackage");

/**
 * FMassSystem-derived subsystem wrapper structs count towards a package's Mass relevance. SmartObjectsModule is
 * the discriminating case: its only Mass content is FMassSystem_SmartObjectSubsystem (no processors, no element
 * structs), so without the system-struct classification its unload would be skipped outright - leaving its
 * UE_DEFINE_MASS_SUBSYSTEM_WRAPPER registration dangling. Also verifies the static wrapper registry itself: by
 * this point every registration has been resolved from static-init function pointers into TObjectKeys (via the
 * registration-broadcast hook or the drain backstop), and none may be stale.
 */
struct FLedger_SystemWrapperStructsCountAsMassRelevant : FAITestBase
{
	virtual bool InstantTest() override
	{
		// SmartObjects is a plugin with no dependency edge from this suite, so a configuration without it is
		// legitimate - skip the SmartObjects-specific halves loudly rather than fail on an unrelated plugin set.
		// The skip gates on actual load state, not on a ledger query: a ledger that failed to see a genuinely
		// loaded module is the defect class under test and must stay a failure, not a skip. The registry-liveness
		// sweep below still runs everywhere.
		const FName SmartObjectsPackageName(TEXT("/Script/SmartObjectsModule"));
		const bool bSmartObjectsLoaded = FModuleManager::Get().IsModuleLoaded(TEXT("SmartObjectsModule"));
		if (bSmartObjectsLoaded)
		{
			AITEST_TRUE("A loaded /Script/SmartObjectsModule is expected to be in the ledger's seen set"
				, MassLedger::HasSeenPackage(SmartObjectsPackageName));
			AITEST_TRUE("A package whose only Mass content is an FMassSystem wrapper struct is expected to be Mass-relevant"
				, MassLedger::IsPackageMassRelevant(SmartObjectsPackageName));
		}
		else
		{
			GetTestRunner().AddExpectedMessagePlain(TEXT("skipping the SmartObjects-specific checks"), EAutomationExpectedMessageFlags::Contains, 1);
			UE_LOGF(LogMass, Warning, "%hs: /Script/SmartObjectsModule is not loaded; skipping the SmartObjects-specific checks.", __FUNCTION__);
		}

		TConstArrayView<UE::Mass::FStaticSubsystemWrapperEntry> Wrappers = UE::Mass::GetStaticSubsystemWrappers();
		AITEST_TRUE("Engine modules register static subsystem wrappers, so the registry is expected to be non-empty"
			, Wrappers.Num() > 0);

		bool bFoundSmartObjectSubsystem = false;
		for (const UE::Mass::FStaticSubsystemWrapperEntry& Entry : Wrappers)
		{
			const UClass* SubsystemClass = Entry.SubsystemClassKey.ResolveObjectPtr();
			const UScriptStruct* WrapperStruct = Entry.WrapperStructKey.ResolveObjectPtr();
			AITEST_NOT_NULL("Every resolved wrapper entry's subsystem class is expected to be alive", SubsystemClass);
			AITEST_NOT_NULL("Every resolved wrapper entry's wrapper struct is expected to be alive", WrapperStruct);
			bFoundSmartObjectSubsystem = bFoundSmartObjectSubsystem
				|| (SubsystemClass->GetFName() == FName(TEXT("SmartObjectSubsystem")));
		}
		if (bSmartObjectsLoaded)
		{
			AITEST_TRUE("USmartObjectSubsystem's UE_DEFINE_MASS_SUBSYSTEM_WRAPPER registration is expected to be resolved in the registry"
				, bFoundSmartObjectSubsystem);
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_SystemWrapperStructsCountAsMassRelevant, "System.Mass.ModuleElementLedger.SystemWrapperStructsCountAsMassRelevant");

/**
 * FTypeManager's TypeInvalidation sweep body, driven directly with a hand-built context: registered subsystem
 * types of an unloading package are dropped along with their wrapper translations, while a subsystem from a
 * package the event does not name survives. The context carries only package names - empty affected sets - which
 * is the conservative full-sweep shape, matched by the sweep's Context.IsUnloading tests. Direct call on this
 * manager's own maps; no ledger, no broadcast. One process-global touch: the survivor has no static wrapper, so
 * its registration mints a dynamic one into the rooted process-wide registry, same as production does for that
 * class.
 */
struct FTypeManager_SweepDropsUnloadingSubsystemTypes : FAITestBase
{
	virtual bool InstantTest() override
	{
		UObject* Owner = NewObject<UMassTestWorldSubsystem>(GetTransientPackage());
		AddAutoDestroyObject(*Owner);
		TSharedRef<FMassEntityManager> EntityManager = MakeShareable(new FMassEntityManager(Owner));
		EntityManager->SetDebugName(TEXT("TypeManagerSweepTest"));
		FMassEntityManagerStorageInitParams InitializationParams;
#if WITH_MASS_CONCURRENT_RESERVE
		InitializationParams.Emplace<FMassEntityManager_InitParams_Concurrent>();
#else
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		InitializationParams.Emplace<FMassEntityManager_InitParams_SingleThreaded>();
PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif // WITH_MASS_CONCURRENT_RESERVE
		EntityManager->Initialize(InitializationParams);
		ON_SCOPE_EXIT
		{
			EntityManager->Deinitialize();
		};

		UE::Mass::Subsystems::RegisterSubsystemType(EntityManager, UMassTestWorldSubsystem::StaticClass()
			, UE::Mass::FSystemTypeTraits::Make<UMassTestWorldSubsystem>());
		UE::Mass::Subsystems::RegisterSubsystemType(EntityManager, UMassTestEngineSubsystem::StaticClass()
			, UE::Mass::FSystemTypeTraits::Make<UMassTestEngineSubsystem>());
		// the survivor: registered from a package the unload event does not name, so the sweep must keep it
		UE::Mass::Subsystems::RegisterSubsystemType(EntityManager, UMassEntitySubsystem::StaticClass()
			, UE::Mass::FSystemTypeTraits::Make(UMassEntitySubsystem::StaticClass()));

		UE::Mass::FTypeManager& TypeManager = EntityManager->GetTypeManager();
		const UScriptStruct* WorldWrapper = TypeManager.FindSystemStructForSubsystem(UMassTestWorldSubsystem::StaticClass());
		AITEST_EQUAL("The registered subsystem is expected to resolve to its static wrapper"
			, WorldWrapper, FMassSystem_TestWorldSubsystem::StaticStruct());
		AITEST_EQUAL("The wrapper is expected to translate back to the subsystem class"
			, TypeManager.FindSubsystemForSystemStruct(WorldWrapper), UMassTestWorldSubsystem::StaticClass());

		// both test subsystems live in this suite's package, so a context naming it sweeps both; a second,
		// unrelated package name in the event must not widen the effect
		UE::Mass::FModuleUnloadContext Context;
		Context.UnloadedPackageNames.Add(TEXT("/Script/MassEntityTestSuite"));
		Context.UnloadedPackageNames.Add(TEXT("/Script/MassLedgerTestTypeManagerSweepUnrelated"));
		TypeManager.OnModulePackagesUnloaded(Context);

		AITEST_NULL("The swept subsystem is expected to no longer resolve to a wrapper"
			, TypeManager.FindSystemStructForSubsystem(UMassTestWorldSubsystem::StaticClass()));
		AITEST_NULL("The swept subsystem's wrapper translation is expected to be gone"
			, TypeManager.FindSubsystemForSystemStruct(FMassSystem_TestWorldSubsystem::StaticStruct()));
		AITEST_NULL("The second subsystem of the same package is expected to be swept too"
			, TypeManager.FindSystemStructForSubsystem(UMassTestEngineSubsystem::StaticClass()));
		AITEST_NOT_NULL("A subsystem from a package the event does not name is expected to survive the sweep"
			, TypeManager.FindSystemStructForSubsystem(UMassEntitySubsystem::StaticClass()));

		// re-registration after a reload-style cycle repopulates cleanly
		UE::Mass::Subsystems::RegisterSubsystemType(EntityManager, UMassTestWorldSubsystem::StaticClass()
			, UE::Mass::FSystemTypeTraits::Make<UMassTestWorldSubsystem>());
		AITEST_EQUAL("Re-registering after the sweep is expected to restore the wrapper resolution"
			, TypeManager.FindSystemStructForSubsystem(UMassTestWorldSubsystem::StaticClass())
			, FMassSystem_TestWorldSubsystem::StaticStruct());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FTypeManager_SweepDropsUnloadingSubsystemTypes
	, "System.Mass.ModuleElementLedger.TypeManagerSweepDropsUnloadingSubsystemTypes");

/**
 * The targeted shape of the same sweep: a context with complete affected sets removes element entries by key off
 * AffectedElementStructs and sweeps subsystem entries through the manager's own subsystem partition. The branch is
 * pinned by an element the targeted path must forgo: registered, package named by the event, absent from the
 * affected set - it survives the targeted sweep and a follow-up conservative one removes it. Same direct-call
 * setup and the same one process-global touch (the survivor's dynamic wrapper) as the conservative-shape test.
 */
struct FTypeManager_TargetedSweepUsesAffectedSets : FAITestBase
{
	virtual bool InstantTest() override
	{
		UObject* Owner = NewObject<UMassTestWorldSubsystem>(GetTransientPackage());
		AddAutoDestroyObject(*Owner);
		TSharedRef<FMassEntityManager> EntityManager = MakeShareable(new FMassEntityManager(Owner));
		EntityManager->SetDebugName(TEXT("TypeManagerTargetedSweepTest"));
		FMassEntityManagerStorageInitParams InitializationParams;
#if WITH_MASS_CONCURRENT_RESERVE
		InitializationParams.Emplace<FMassEntityManager_InitParams_Concurrent>();
#else
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		InitializationParams.Emplace<FMassEntityManager_InitParams_SingleThreaded>();
PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif // WITH_MASS_CONCURRENT_RESERVE
		EntityManager->Initialize(InitializationParams);
		ON_SCOPE_EXIT
		{
			EntityManager->Deinitialize();
		};

		UE::Mass::Subsystems::RegisterSubsystemType(EntityManager, UMassTestWorldSubsystem::StaticClass()
			, UE::Mass::FSystemTypeTraits::Make<UMassTestWorldSubsystem>());
		// the survivor: registered from a package the unload event does not name, so the sweep must keep it
		UE::Mass::Subsystems::RegisterSubsystemType(EntityManager, UMassEntitySubsystem::StaticClass()
			, UE::Mass::FSystemTypeTraits::Make(UMassEntitySubsystem::StaticClass()));

		UE::Mass::FTypeManager& TypeManager = EntityManager->GetTypeManager();
		TypeManager.RegisterType(FTestSharedFragment_Int::StaticStruct(), UE::Mass::FSharedFragmentTypeTraits::Make<FTestSharedFragment_Int>());
		// the branch pin: deliberately absent from the affected set below, so the targeted path must leave it
		// alone where the conservative scan would remove it
		TypeManager.RegisterType(FTestSharedFragment_Float::StaticStruct(), UE::Mass::FSharedFragmentTypeTraits::Make<FTestSharedFragment_Float>());
		AITEST_NOT_NULL("The element entry is expected to be registered before the sweep"
			, TypeManager.GetTypeInfo(TObjectKey<const UStruct>(FTestSharedFragment_Int::StaticStruct())));
		AITEST_NOT_NULL("The branch-pinning element entry is expected to be registered before the sweep"
			, TypeManager.GetTypeInfo(TObjectKey<const UStruct>(FTestSharedFragment_Float::StaticStruct())));

		// subsystem removal is partition-driven off the package names; AffectedSystemStructs is deliberately not
		// populated, since the targeted branch never reads it
		UE::Mass::FModuleUnloadContext Context;
		Context.UnloadedPackageNames.Add(TEXT("/Script/MassEntityTestSuite"));
		Context.AffectedElementStructs.Add(FTestSharedFragment_Int::StaticStruct());
		Context.bAffectedSetsComplete = true;
		TypeManager.OnModulePackagesUnloaded(Context);

		AITEST_NULL("The element entry named by the affected set is expected to be removed by key"
			, TypeManager.GetTypeInfo(TObjectKey<const UStruct>(FTestSharedFragment_Int::StaticStruct())));
		AITEST_NOT_NULL("An element of a named package but absent from the complete affected set is expected to survive the targeted path"
			, TypeManager.GetTypeInfo(TObjectKey<const UStruct>(FTestSharedFragment_Float::StaticStruct())));
		AITEST_NULL("The unloading subsystem is expected to be swept through the subsystem partition"
			, TypeManager.FindSystemStructForSubsystem(UMassTestWorldSubsystem::StaticClass()));
		AITEST_NULL("The swept subsystem's wrapper translation is expected to be gone"
			, TypeManager.FindSubsystemForSystemStruct(FMassSystem_TestWorldSubsystem::StaticStruct()));
		AITEST_NOT_NULL("A subsystem from a package the event does not name is expected to survive the targeted sweep"
			, TypeManager.FindSystemStructForSubsystem(UMassEntitySubsystem::StaticClass()));

		// the same event with incomplete sets takes the conservative scan, which collects what the targeted path forwent
		UE::Mass::FModuleUnloadContext ConservativeContext;
		ConservativeContext.UnloadedPackageNames.Add(TEXT("/Script/MassEntityTestSuite"));
		TypeManager.OnModulePackagesUnloaded(ConservativeContext);
		AITEST_NULL("The conservative scan is expected to remove the element the targeted path forwent"
			, TypeManager.GetTypeInfo(TObjectKey<const UStruct>(FTestSharedFragment_Float::StaticStruct())));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FTypeManager_TargetedSweepUsesAffectedSets, "System.Mass.ModuleElementLedger.TypeManagerTargetedSweepUsesAffectedSets");

/**
 * Unloading a package the ledger never observed registering indicates a provenance hole; the ledger is expected to
 * complain and conservatively run the full sweep, handing participants the raw package list.
 */
struct FLedger_UnseenPackageRunsFullSweep : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UPackage* FakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestNeverRegistered"));
		AITEST_NOT_NULL("Test package is expected to be created", FakePackage);
		AITEST_FALSE("Test package is expected to be unknown to the ledger", MassLedger::HasSeenPackage(FakePackage->GetFName()));

		GetTestRunner().AddExpectedMessagePlain(TEXT("never observed registering"), EAutomationExpectedMessageFlags::Contains, 1);

		TArray<UE::Mass::EModuleUnloadStage> StagesSeen;
		bool bSawRawPackage = true;
		UE::Mass::FModuleUnloadParticipantHandle Handle = MassLedger::RegisterUnloadParticipant(
			[&StagesSeen, &bSawRawPackage, FakePackage](const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext& Context)
			{
				StagesSeen.Add(Stage);
				bSawRawPackage = bSawRawPackage && Context.Packages.Contains(FakePackage);
			}
			, TEXT("LedgerTestParticipant"));

		UPackage* Packages[] = { FakePackage };
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(Packages);

		MassLedger::UnregisterUnloadParticipant(Handle);

		AITEST_EQUAL("The participant is expected to be invoked once per stage", StagesSeen.Num(), static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX));
		for (int32 StageIndex = 0; StageIndex < StagesSeen.Num(); ++StageIndex)
		{
			AITEST_EQUAL("Stages are expected to run in declaration order", static_cast<int32>(StagesSeen[StageIndex]), StageIndex);
		}
		AITEST_TRUE("Every stage is expected to carry the raw unloaded package list", bSawRawPackage);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_UnseenPackageRunsFullSweep, "System.Mass.ModuleElementLedger.UnseenPackageRunsFullSweep");

/**
 * A module-unload broadcast arriving while a sweep is running is expected to be flagged, kept out of the sweep in
 * flight, and deferred rather than dropped - the nested event's types die when its broadcast returns regardless,
 * so a later flush must still replay their sweep.
 */
struct FLedger_ReentrantBroadcastDeferred : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UPackage* FakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestReentrant"));
		AITEST_NOT_NULL("Test package is expected to be created", FakePackage);

		// one classification per sweep that actually runs: the outer broadcast and the deferred replay
		GetTestRunner().AddExpectedMessagePlain(TEXT("never observed registering"), EAutomationExpectedMessageFlags::Contains, 2);
		GetTestRunner().AddExpectedMessagePlain(TEXT("Re-entrant module-unload broadcast"), EAutomationExpectedMessageFlags::Contains, 1);

		int32 InvocationCount = 0;
		bool bRebroadcastDone = false;
		UE::Mass::FModuleUnloadParticipantHandle Handle = MassLedger::RegisterUnloadParticipant(
			[&InvocationCount, &bRebroadcastDone, FakePackage](const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext&)
			{
				++InvocationCount;
				if (Stage == UE::Mass::EModuleUnloadStage::ProcessorSweep && !bRebroadcastDone)
				{
					bRebroadcastDone = true;
					UPackage* InnerPackages[] = { FakePackage };
					FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(InnerPackages);
				}
			}
			, TEXT("LedgerTestParticipant"));
		// Runs on every exit path, the AITEST early returns included: the participant captures locals by reference
		// on the live ledger, and a latched nested event left behind would replay into some later test's flush -
		// so unregister first, then drain.
		ON_SCOPE_EXIT
		{
			MassLedger::UnregisterUnloadParticipant(Handle);
			MassLedger::FlushDeferredSweep();
		};

		UPackage* Packages[] = { FakePackage };
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(Packages);

		// sampled rather than asserted here, so that both sweeps the expectations above count have run before any
		// assertion can return
		const bool bRebroadcastAttempted = bRebroadcastDone;
		const int32 InvocationsAfterOuterSweep = InvocationCount;

		// the nested event was latched, not lost: the flush replays its full stage sequence
		MassLedger::FlushDeferredSweep();

		AITEST_TRUE("The re-entrant broadcast is expected to have been attempted", bRebroadcastAttempted);
		AITEST_EQUAL("The nested event is expected to sit the running sweep out, leaving one invocation per stage"
			, InvocationsAfterOuterSweep, static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX));
		AITEST_EQUAL("The deferred nested event is expected to replay in full on the next flush"
			, InvocationCount, 2 * static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX));

		// nothing left latched, so the scope exit's drain is a no-op on the success path
		MassLedger::FlushDeferredSweep();
		AITEST_EQUAL("A flush with nothing deferred is expected to be a no-op"
			, InvocationCount, 2 * static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_ReentrantBroadcastDeferred, "System.Mass.ModuleElementLedger.ReentrantBroadcastDeferred");

/**
 * Registering a participant while a sweep is running is expected to succeed, to contribute nothing to the sweep in
 * flight, and to take part in every stage of the next one.
 */
struct FLedger_RegistrationDuringSweepDeferred : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		// detached: driven directly, so production participants never see these sweeps, and an early assertion
		// failure destroys the ledger with this frame instead of leaving dangling captures registered
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);
		UPackage* FakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestMidSweepRegistration"));
		AITEST_NOT_NULL("Test package is expected to be created", FakePackage);

		GetTestRunner().AddExpectedMessagePlain(TEXT("never observed registering"), EAutomationExpectedMessageFlags::Contains, 2);

		int32 MidSweepStageCount = 0;
		UE::Mass::FModuleUnloadParticipantHandle MidSweepHandle;
		UE::Mass::FModuleUnloadParticipantHandle Handle = Ledger.RegisterUnloadParticipant(
			[&Ledger, &MidSweepStageCount, &MidSweepHandle]
			(const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext&)
			{
				if (Stage == UE::Mass::EModuleUnloadStage::SafePoint && MidSweepHandle.IsValid() == false)
				{
					MidSweepHandle = Ledger.RegisterUnloadParticipant(
						[&MidSweepStageCount](const UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&)
						{
							++MidSweepStageCount;
						}
						, TEXT("LedgerTestMidSweepParticipant"));
				}
			}
			, TEXT("LedgerTestParticipant"));

		UPackage* Packages[] = { FakePackage };
		Ledger.OnModulePackagesUnloaded(Packages);

		// sampled rather than asserted here, so that both broadcasts the expectation above counts have run before any
		// assertion can return
		const bool bMidSweepHandleValid = MidSweepHandle.IsValid();
		const int32 StageCountAfterFirstSweep = MidSweepStageCount;

		// a second broadcast, by which point the deferred registration has been merged in
		Ledger.OnModulePackagesUnloaded(Packages);

		AITEST_TRUE("Registration during a sweep is expected to yield a valid handle", bMidSweepHandleValid);
		AITEST_EQUAL("The deferred participant is expected to sit the in-flight sweep out", StageCountAfterFirstSweep, 0);
		AITEST_EQUAL("The deferred participant is expected to receive every stage of the next sweep", MidSweepStageCount
			, static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX));

		Ledger.UnregisterUnloadParticipant(MidSweepHandle);
		Ledger.UnregisterUnloadParticipant(Handle);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_RegistrationDuringSweepDeferred, "System.Mass.ModuleElementLedger.RegistrationDuringSweepDeferred");

/**
 * Unregistering a participant from inside a sweep is expected to take effect immediately - it receives no further
 * stages of that sweep - and to leave the ledger with a compacted participant list afterwards.
 */
struct FLedger_UnregistrationDuringSweepIsImmediate : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		// detached: see FLedger_RegistrationDuringSweepDeferred
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);
		UPackage* FakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestMidSweepUnregistration"));
		AITEST_NOT_NULL("Test package is expected to be created", FakePackage);

		int32 VictimStageCount = 0;
		UE::Mass::FModuleUnloadParticipantHandle VictimHandle = Ledger.RegisterUnloadParticipant(
			[&VictimStageCount](const UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&)
			{
				++VictimStageCount;
			}
			, TEXT("LedgerTestVictimParticipant"));
		// without this, the at-most-SafePoint assertion below is also satisfied by a victim that never existed
		AITEST_TRUE("Victim registration is expected to succeed", VictimHandle.IsValid());

		// registered second so that, within the SafePoint stage, the victim may or may not have run already;
		// either way it must receive nothing from InstanceData onwards
		UE::Mass::FModuleUnloadParticipantHandle KillerHandle = Ledger.RegisterUnloadParticipant(
			[&Ledger, &VictimHandle](const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext&)
			{
				if (Stage == UE::Mass::EModuleUnloadStage::SafePoint)
				{
					Ledger.UnregisterUnloadParticipant(VictimHandle);
				}
			}
			, TEXT("LedgerTestKillerParticipant"));

		// registered past the early return above, and covering both broadcasts below: a positive-count expectation
		// left unmatched reports its own error alongside the real failure
		GetTestRunner().AddExpectedMessagePlain(TEXT("never observed registering"), EAutomationExpectedMessageFlags::Contains, 2);

		UPackage* Packages[] = { FakePackage };
		Ledger.OnModulePackagesUnloaded(Packages);

		// sampled rather than asserted here, so that both broadcasts the expectation above counts have run before any
		// assertion can return
		const bool bHandleResetByFirstSweep = (VictimHandle.IsValid() == false);
		const int32 StageCountAfterFirstSweep = VictimStageCount;

		// the unregistration must have survived the sweep's compaction, so a second broadcast reaches nothing
		Ledger.OnModulePackagesUnloaded(Packages);

		AITEST_TRUE("Unregistering is expected to have reset the handle", bHandleResetByFirstSweep);
		AITEST_TRUE("The unregistered participant is expected to have received at most the SafePoint stage", StageCountAfterFirstSweep <= 1);
		AITEST_EQUAL("The unregistered participant is expected to be gone from later sweeps", VictimStageCount, StageCountAfterFirstSweep);

		Ledger.UnregisterUnloadParticipant(KillerHandle);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_UnregistrationDuringSweepIsImmediate, "System.Mass.ModuleElementLedger.UnregistrationDuringSweepIsImmediate");

/** With two participants registered, all of them are expected to finish stage N before any of them starts stage N+1. */
struct FLedger_StageBarrier : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UPackage* FakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestStageBarrier"));
		AITEST_NOT_NULL("Test package is expected to be created", FakePackage);

		GetTestRunner().AddExpectedMessagePlain(TEXT("never observed registering"), EAutomationExpectedMessageFlags::Contains, 1);

		using FInvocationRecord = TPair<int32 /*ParticipantIndex*/, UE::Mass::EModuleUnloadStage>;
		TArray<FInvocationRecord> Invocations;

		auto MakeRecordingParticipant = [&Invocations](const int32 ParticipantIndex)
		{
			return [&Invocations, ParticipantIndex](const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext&)
			{
				Invocations.Emplace(ParticipantIndex, Stage);
			};
		};

		UE::Mass::FModuleUnloadParticipantHandle HandleA
			= MassLedger::RegisterUnloadParticipant(MakeRecordingParticipant(0), TEXT("LedgerTestParticipantA"));
		UE::Mass::FModuleUnloadParticipantHandle HandleB
			= MassLedger::RegisterUnloadParticipant(MakeRecordingParticipant(1), TEXT("LedgerTestParticipantB"));

		UPackage* Packages[] = { FakePackage };
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(Packages);

		MassLedger::UnregisterUnloadParticipant(HandleA);
		MassLedger::UnregisterUnloadParticipant(HandleB);

		constexpr int32 NumParticipants = 2;
		constexpr int32 NumStages = static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX);
		AITEST_EQUAL("Every participant is expected to run once per stage", Invocations.Num(), NumParticipants * NumStages);

		for (int32 StageIndex = 0; StageIndex < NumStages; ++StageIndex)
		{
			int32 ParticipantsSeen = 0;
			for (int32 SlotIndex = 0; SlotIndex < NumParticipants; ++SlotIndex)
			{
				const FInvocationRecord& Record = Invocations[StageIndex * NumParticipants + SlotIndex];
				AITEST_EQUAL("No participant is expected to start a stage before all participants finished the previous one"
					, static_cast<int32>(Record.Value), StageIndex);
				ParticipantsSeen |= 1 << Record.Key;
			}
			AITEST_EQUAL("Every participant is expected to run in every stage", ParticipantsSeen, (1 << NumParticipants) - 1);
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_StageBarrier, "System.Mass.ModuleElementLedger.StageBarrier");

/** Raw callables must declare their provenance; a valid declaration keeps the owning package relevant until unregistered. */
struct FLedger_CallableProvenance : FAITestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		GetTestRunner().AddExpectedMessagePlain(TEXT("requires valid provenance"), EAutomationExpectedMessageFlags::Contains, 1);
		UE::Mass::FCallableProvenanceHandle InvalidHandle = MassLedger::RegisterCallableProvenance(FName());
		AITEST_FALSE("Registration without provenance is expected to be rejected", InvalidHandle.IsValid());

		const FName ProvenancePackageName(TEXT("/Script/MassLedgerTestCallableProvenance"));
		AITEST_FALSE("The provenance package is expected to start out not Mass-relevant", MassLedger::IsPackageMassRelevant(ProvenancePackageName));

		UE::Mass::FCallableProvenanceHandle Handle = MassLedger::RegisterCallableProvenance(ProvenancePackageName);
		AITEST_TRUE("Registration with valid provenance is expected to succeed", Handle.IsValid());
		AITEST_TRUE("A live callable registration is expected to make its package Mass-relevant", MassLedger::IsPackageMassRelevant(ProvenancePackageName));

		MassLedger::UnregisterCallableProvenance(Handle);
		AITEST_FALSE("The handle is expected to be reset by unregistration", Handle.IsValid());
		AITEST_FALSE("The package is expected to lose relevance once its last callable is unregistered"
			, MassLedger::IsPackageMassRelevant(ProvenancePackageName));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_CallableProvenance, "System.Mass.ModuleElementLedger.CallableProvenance");

/**
 * On-demand module load is expected to feed the ledger via the registration delegate.
 * Relies on the MassUnloadingTestModule sacrificial module; a binary missing it fails the test outright, since the
 * module is a declared dependency of this suite.
 */
struct FLedger_OnDemandModuleRegistration : FAITestBase
{
	virtual bool InstantTest() override
	{
		// absence is a broken binary, not a skip: the module is a declared dependency of this test suite
		AITEST_TRUE("MassUnloadingTestModule is expected to be present - it is a declared dependency of this suite"
			, FModuleManager::Get().ModuleExists(TEXT("MassUnloadingTestModule")));

		FModuleManager::Get().LoadModule(TEXT("MassUnloadingTestModule"));

		const FName TestModulePackageName(TEXT("/Script/MassUnloadingTestModule"));

		// other tests may have already simulated an unload of this module's package, making the ledger drop its
		// provenance record (the module itself stays loaded, so the registration delegate won't re-fire on its own);
		// re-broadcasting the registration exercises the same delegate path the on-demand load went through
		if (MassLedger::IsPackageMassRelevant(TestModulePackageName) == false)
		{
			UE::Mass::Test::UnloadingModule::BroadcastRegisteredFor(TEXT("MassUnloadingTestModule"));
		}

		AITEST_TRUE("The on-demand loaded module is expected to be in the ledger's seen set", MassLedger::HasSeenPackage(TestModulePackageName));
		AITEST_TRUE("The on-demand loaded module defines Mass types and is expected to be Mass-relevant"
			, MassLedger::IsPackageMassRelevant(TestModulePackageName));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_OnDemandModuleRegistration, "System.Mass.ModuleElementLedger.OnDemandModuleRegistration");

/**
 * AITestSuite is a loaded script module that defines no Mass types, and UMockAI is a UObject-derived hierarchy
 * living in it - between them they give these tests a package the ledger has seen and classified Mass-free, plus a
 * class hierarchy in that package to point the tracked-class filter at.
 *
 * Registering a tracked base class is process-global and has no matching unregister, so each test below undoes
 * itself by simulating an unload of the package: that drops the package record and prunes the tracked base class,
 * returning the ledger to its starting state whichever order the tests run in. The reset happens before the
 * assertions so a failing expectation cannot leak state into the next test; the tests assert Reset()'s result and
 * assert the sacrificial premise before registering, since a Reset that refuses to broadcast cannot undo anything.
 */
namespace TrackedBaseClass
{
	const FName PackageName(TEXT("/Script/AITestSuite"));

	/**
	 * Simulates an unload of the tracked base class's package, undoing whatever the test registered.
	 * @return whether the package was found, passed the sacrificial-package premise, and the broadcast ran -
	 * callers assert on it so a fourth caller cannot silently inherit an unguarded live broadcast.
	 */
	[[nodiscard]] bool Reset()
	{
		UPackage* Package = FindPackage(nullptr, *PackageName.ToString());
		if (Package == nullptr || IsPackageSafeToBroadcastUnloadFor(Package) == false)
		{
			return false;
		}
		UPackage* Packages[] = { Package };
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(Packages);
		return true;
	}
} // namespace TrackedBaseClass

/**
 * Registering an additional base class is expected to attribute its already-loaded hierarchy to the defining
 * packages, making a previously Mass-free package relevant, and to be idempotent.
 */
struct FLedger_TrackedBaseClassBackfill : FAITestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UPackage* SacrificialPackage = FindPackage(nullptr, *TrackedBaseClass::PackageName.ToString());
		AITEST_NOT_NULL("The tracked base class package is expected to be loaded", SacrificialPackage);
		AITEST_TRUE("The sacrificial package must define no USubsystem and no FMassSystem wrapper (see IsPackageSafeToBroadcastUnloadFor)"
			, IsPackageSafeToBroadcastUnloadFor(SacrificialPackage));
		const bool bSeenUpFront = MassLedger::HasSeenPackage(TrackedBaseClass::PackageName);
		const bool bRelevantUpFront = MassLedger::IsPackageMassRelevant(TrackedBaseClass::PackageName);

		MassLedger::RegisterTrackedBaseClass(UMockAI::StaticClass());
		const bool bRelevantAfterRegistration = MassLedger::IsPackageMassRelevant(TrackedBaseClass::PackageName);

		// a repeat registration returns early; the package must not lose its record over it
		MassLedger::RegisterTrackedBaseClass(UMockAI::StaticClass());
		const bool bRelevantAfterRepeat = MassLedger::IsPackageMassRelevant(TrackedBaseClass::PackageName);

		const bool bResetRan = TrackedBaseClass::Reset();
		const bool bRelevantAfterReset = MassLedger::IsPackageMassRelevant(TrackedBaseClass::PackageName);

		AITEST_TRUE("The tracked base class package is expected to be in the ledger's seen set", bSeenUpFront);
		AITEST_FALSE("The tracked base class package is expected to start out not Mass-relevant", bRelevantUpFront);
		AITEST_TRUE("Registering a tracked base class is expected to make its package Mass-relevant", bRelevantAfterRegistration);
		AITEST_TRUE("A repeat registration is expected to be a no-op rather than drop the record", bRelevantAfterRepeat);
		AITEST_TRUE("The reset broadcast is expected to have run on a safe, loaded package", bResetRan);
		AITEST_FALSE("Unloading the package is expected to drop the record the registration created", bRelevantAfterReset);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_TrackedBaseClassBackfill, "System.Mass.ModuleElementLedger.TrackedBaseClassBackfill");

/**
 * A tracked base class registered while a sweep is in flight is expected to be backfilled normally as long as its
 * own package is not the one being unloaded. Only the unloading packages are skipped, since a record created for
 * them would survive as dead weight after the sweep drops the rest.
 */
struct FLedger_TrackedBaseClassDuringUnrelatedSweep : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		// asserted before the registration below: Reset()'s failure path skips the broadcast, so a failed premise
		// discovered only there would leave the tracked-class registration behind for every later test
		{
			UPackage* SacrificialPackage = FindPackage(nullptr, *TrackedBaseClass::PackageName.ToString());
			AITEST_NOT_NULL("The tracked base class package is expected to be loaded", SacrificialPackage);
			AITEST_TRUE("The sacrificial package must define no USubsystem and no FMassSystem wrapper (see IsPackageSafeToBroadcastUnloadFor)"
				, IsPackageSafeToBroadcastUnloadFor(SacrificialPackage));
		}
		UPackage* FakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestTrackedBaseClassSweep"));
		AITEST_NOT_NULL("Test package is expected to be created", FakePackage);

		GetTestRunner().AddExpectedMessagePlain(TEXT("never observed registering"), EAutomationExpectedMessageFlags::Contains, 1);

		const bool bRelevantUpFront = MassLedger::IsPackageMassRelevant(TrackedBaseClass::PackageName);

		// an unseen package forces a full sweep, which is when the registration below happens
		bool bRegisteredMidSweep = false;
		UE::Mass::FModuleUnloadParticipantHandle Handle = MassLedger::RegisterUnloadParticipant(
			[&bRegisteredMidSweep](const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext&)
			{
				if (Stage == UE::Mass::EModuleUnloadStage::ProcessorSweep && bRegisteredMidSweep == false)
				{
					bRegisteredMidSweep = true;
					MassLedger::RegisterTrackedBaseClass(UMockAI::StaticClass());
				}
			}
			, TEXT("LedgerTestTrackedBaseClassParticipant"));

		UPackage* Packages[] = { FakePackage };
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(Packages);

		const bool bRelevantAfterSweep = MassLedger::IsPackageMassRelevant(TrackedBaseClass::PackageName);

		MassLedger::UnregisterUnloadParticipant(Handle);
		const bool bResetRan = TrackedBaseClass::Reset();

		AITEST_FALSE("The tracked base class package is expected to start out not Mass-relevant", bRelevantUpFront);
		AITEST_TRUE("The mid-sweep registration is expected to have run", bRegisteredMidSweep);
		AITEST_TRUE("The reset broadcast is expected to have run on a safe, loaded package", bResetRan);
		AITEST_TRUE("A package the sweep is not unloading is expected to be backfilled even mid-sweep", bRelevantAfterSweep);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_TrackedBaseClassDuringUnrelatedSweep, "System.Mass.ModuleElementLedger.TrackedBaseClassDuringUnrelatedSweep");

/**
 * A tracked base class whose own package is the one being unloaded must not be recorded: the sweep drops the
 * package's record on the way out, and anything added during the sweep would linger as a permanently non-empty set
 * of dead weak pointers.
 */
struct FLedger_TrackedBaseClassDuringOwnSweep : FAITestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UPackage* TargetPackage = FindPackage(nullptr, *TrackedBaseClass::PackageName.ToString());
		AITEST_NOT_NULL("The tracked base class package is expected to be loaded", TargetPackage);
		AITEST_TRUE("The sacrificial package must define no USubsystem and no FMassSystem wrapper (see IsPackageSafeToBroadcastUnloadFor)"
			, IsPackageSafeToBroadcastUnloadFor(TargetPackage));

		const bool bRelevantUpFront = MassLedger::IsPackageMassRelevant(TrackedBaseClass::PackageName);

		// the package is seen and Mass-free, so the sweep would early-out before any participant runs; a callable
		// registration against it is the cheapest way to make it relevant without touching the tracked-class filter
		UE::Mass::FCallableProvenanceHandle ProvenanceHandle = MassLedger::RegisterCallableProvenance(TrackedBaseClass::PackageName);

		bool bRegisteredMidSweep = false;
		UE::Mass::FModuleUnloadParticipantHandle Handle = MassLedger::RegisterUnloadParticipant(
			[&bRegisteredMidSweep](const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext&)
			{
				if (Stage == UE::Mass::EModuleUnloadStage::ProcessorSweep && bRegisteredMidSweep == false)
				{
					bRegisteredMidSweep = true;
					MassLedger::RegisterTrackedBaseClass(UMockAI::StaticClass());
				}
			}
			, TEXT("LedgerTestTrackedBaseClassOwnSweepParticipant"));

		UPackage* Packages[] = { TargetPackage };
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(Packages);

		// the sweep drops the package's record on the way out, taking the callable registration with it, so the
		// only thing that could still make the package relevant is a mid-sweep tracked-class backfill
		const bool bRelevantAfterSweep = MassLedger::IsPackageMassRelevant(TrackedBaseClass::PackageName);

		MassLedger::UnregisterUnloadParticipant(Handle);
		MassLedger::UnregisterCallableProvenance(ProvenanceHandle);

		AITEST_FALSE("The tracked base class package is expected to start out not Mass-relevant", bRelevantUpFront);
		AITEST_TRUE("The mid-sweep registration is expected to have run", bRegisteredMidSweep);
		AITEST_FALSE("A package the sweep is unloading is expected not to be recorded mid-sweep", bRelevantAfterSweep);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_TrackedBaseClassDuringOwnSweep, "System.Mass.ModuleElementLedger.TrackedBaseClassDuringOwnSweep");

/**
 * A live callable-provenance registration is expected to make an otherwise Mass-free package's unload run the
 * sweep instead of skipping it - the relevance decision is the registration's whole observable effect.
 */
struct FLedger_CallableProvenanceForcesSweep : FAITestBase
{
	virtual bool InstantTest() override
	{
		// detached: the "unload" of a live, not-actually-unloading package must not reach production participants
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);

		UPackage* InputCorePackage = FindPackage(nullptr, TEXT("/Script/InputCore"));
		AITEST_NOT_NULL("/Script/InputCore package is expected to be loaded", InputCorePackage);
		AITEST_FALSE("/Script/InputCore is expected to start out not Mass-relevant", Ledger.IsPackageMassRelevant(InputCorePackage->GetFName()));

		UE::Mass::FCallableProvenanceHandle ProvenanceHandle = Ledger.RegisterCallableProvenance(InputCorePackage->GetFName());
		AITEST_TRUE("Callable registration is expected to succeed", ProvenanceHandle.IsValid());

		int32 InvocationCount = 0;
		UE::Mass::FModuleUnloadParticipantHandle Handle = Ledger.RegisterUnloadParticipant(
			[&InvocationCount](const UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&)
			{
				++InvocationCount;
			}
			, TEXT("LedgerTestParticipant"));

		UPackage* Packages[] = { InputCorePackage };
		Ledger.OnModulePackagesUnloaded(Packages);

		Ledger.UnregisterUnloadParticipant(Handle);
		// the sweep dropped the package's record, taking the callable registration with it; unregistering the
		// stale handle is expected to be a harmless no-op that still resets it
		Ledger.UnregisterCallableProvenance(ProvenanceHandle);

		AITEST_EQUAL("A live callable registration is expected to make the package's unload sweep run"
			, InvocationCount, static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX));
		AITEST_FALSE("The package is expected to be Mass-free again once the sweep dropped its record"
			, Ledger.IsPackageMassRelevant(InputCorePackage->GetFName()));
		AITEST_FALSE("Unregistering after the sweep is expected to still reset the handle", ProvenanceHandle.IsValid());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_CallableProvenanceForcesSweep, "System.Mass.ModuleElementLedger.CallableProvenanceForcesSweep");

/**
 * Subclasses of a tracked base class arriving through the registration delegate AFTER the base was registered are
 * expected to be attributed to their packages - the "types from modules loaded later" half of the tracked-class
 * contract, which the backfill tests do not touch. Uses a detached ledger: UDeveloperSettings lives in a different
 * package than its Mass subclasses, so the sweep that drops the subclass package's record leaves the tracked base
 * in the filter, and re-registering the package exercises the delegate pickup in isolation.
 */
struct FLedger_TrackedBaseClassDelegatePickup : FAITestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);

		// keyed off UMassSettings' actual package so the test relocates with the class instead of breaking on the
		// literal; the premise is only that the package defines no processors or element structs of its own
		UPackage* SubclassPackage = UMassSettings::StaticClass()->GetPackage();
		const FName SubclassPackageName = SubclassPackage->GetFName();
		const FName SubclassModuleName(*FPackageName::GetShortName(SubclassPackageName));
		AITEST_FALSE("The subclass package is expected to start out not Mass-relevant", Ledger.IsPackageMassRelevant(SubclassPackageName));

		// backfill path: registering the base attributes the already-loaded subclass (UMassSettings)
		Ledger.RegisterTrackedBaseClass(UDeveloperSettings::StaticClass());
		AITEST_TRUE("Registering the tracked base is expected to attribute already-loaded subclasses"
			, Ledger.IsPackageMassRelevant(SubclassPackageName));

		// drop the package's record via an unload; the base class survives in the filter, its package is not unloading
		UPackage* Packages[] = { SubclassPackage };
		Ledger.OnModulePackagesUnloaded(Packages);
		AITEST_FALSE("The sweep is expected to have dropped the package's record", Ledger.IsPackageMassRelevant(SubclassPackageName));

		// The delegate pickup path: the package "loads again" and its registration broadcast re-enumerates it
		// through the still-tracked filter. SkippedCDO deliberately - it is the terminal status real
		// preemptive-CDO-disabled configurations broadcast, and nothing else in the suite exercises it.
		Ledger.OnCompiledInUObjectsRegistered(SubclassModuleName, ECompiledInUObjectsRegisteredStatus::SkippedCDO);
		AITEST_TRUE("A module registering after the base was tracked is expected to have its subclasses attributed"
			, Ledger.IsPackageMassRelevant(SubclassPackageName));

		// a module with no script package at all stays "seen with no record" rather than erroring
		Ledger.OnCompiledInUObjectsRegistered(TEXT("MassLedgerTestNoSuchModule"), ECompiledInUObjectsRegisteredStatus::PostCDO);
		AITEST_TRUE("A module with no UObjects is expected to end up seen", Ledger.HasSeenPackage(TEXT("/Script/MassLedgerTestNoSuchModule")));
		AITEST_FALSE("A module with no UObjects is expected to end up not relevant"
			, Ledger.IsPackageMassRelevant(TEXT("/Script/MassLedgerTestNoSuchModule")));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_TrackedBaseClassDelegatePickup, "System.Mass.ModuleElementLedger.TrackedBaseClassDelegatePickup");

/**
 * Retirement is expected to clear all state and reject registration; revival is expected to rebuild provenance by
 * re-running the backfill and to accept registrations again. Runs on a detached instance so the process-wide
 * ledger and its production participants are never touched.
 */
struct FLedger_RetireRevive : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);

		const FName MassCorePackageName(TEXT("/Script/MassCore"));
		AITEST_TRUE("A fresh detached ledger is expected to have backfilled provenance", Ledger.IsPackageMassRelevant(MassCorePackageName));

		int32 PreRetireInvocations = 0;
		UE::Mass::FModuleUnloadParticipantHandle PreRetireHandle = Ledger.RegisterUnloadParticipant(
			[&PreRetireInvocations](const UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&)
			{
				++PreRetireInvocations;
			}
			, TEXT("LedgerTestPreRetireParticipant"));
		AITEST_TRUE("Registration before retirement is expected to succeed", PreRetireHandle.IsValid());

		Ledger.Retire();
		AITEST_TRUE("The ledger is expected to report itself retired", Ledger.IsRetired());
		AITEST_FALSE("A retired ledger is expected to have forgotten its provenance", Ledger.HasSeenPackage(MassCorePackageName));

		GetTestRunner().AddExpectedMessagePlain(TEXT("with a retired ledger"), EAutomationExpectedMessageFlags::Contains, 1);
		UE::Mass::FModuleUnloadParticipantHandle RejectedHandle = Ledger.RegisterUnloadParticipant(
			[](const UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&) {}
			, TEXT("LedgerTestRejectedParticipant"));
		AITEST_FALSE("Registration into a retired ledger is expected to be rejected", RejectedHandle.IsValid());

		Ledger.Initialize();
		AITEST_FALSE("A revived ledger is expected to no longer report itself retired", Ledger.IsRetired());
		AITEST_TRUE("Revival is expected to rebuild provenance via the backfill", Ledger.IsPackageMassRelevant(MassCorePackageName));

		int32 PostReviveInvocations = 0;
		UE::Mass::FModuleUnloadParticipantHandle PostReviveHandle = Ledger.RegisterUnloadParticipant(
			[&PostReviveInvocations](const UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&)
			{
				++PostReviveInvocations;
			}
			, TEXT("LedgerTestPostReviveParticipant"));
		AITEST_TRUE("Registration after revival is expected to succeed", PostReviveHandle.IsValid());

		GetTestRunner().AddExpectedMessagePlain(TEXT("never observed registering"), EAutomationExpectedMessageFlags::Contains, 1);
		// created after the revival on purpose: Initialize()'s backfill enumerates every script package, so a
		// package created earlier would be seen and the expected-message count above would be wrong
		UPackage* FakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestRetireRevive"));
		// a null entry is a supported input; it must be skipped rather than crash or affect classification
		UPackage* Packages[] = { nullptr, FakePackage };
		Ledger.OnModulePackagesUnloaded(Packages);

		AITEST_EQUAL("A participant registered before retirement is expected to stay forgotten after revival", PreRetireInvocations, 0);
		AITEST_EQUAL("A participant registered after revival is expected to be driven"
			, PostReviveInvocations, static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX));

		// the seam's whole justification: a detached instance is not subscribed, so a real global broadcast must
		// not reach it. InputCore is seen and Mass-free process-wide, so the live ledger skips it ensure-free.
		UPackage* InputCorePackage = FindPackage(nullptr, TEXT("/Script/InputCore"));
		AITEST_NOT_NULL("/Script/InputCore package is expected to be loaded", InputCorePackage);
		AITEST_TRUE("The sacrificial package must define no USubsystem and no FMassSystem wrapper (see IsPackageSafeToBroadcastUnloadFor)"
			, IsPackageSafeToBroadcastUnloadFor(InputCorePackage));
		UPackage* GlobalPackages[] = { InputCorePackage };
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(GlobalPackages);
		AITEST_EQUAL("A global broadcast is expected not to reach a detached instance"
			, PostReviveInvocations, static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX));

		Ledger.UnregisterUnloadParticipant(PostReviveHandle);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_RetireRevive, "System.Mass.ModuleElementLedger.RetireRevive");

/**
 * The participant handle's generation stamp: registration stamps the issuing instance's generation, retirement
 * re-draws it, and IsParticipantRegistrationCurrent is the staleness query holders re-register through. Also the
 * cross-instance rule: generations are process-globally unique, so a handle is current only on the instance that
 * issued it. Detached instances, driven directly.
 */
struct FLedger_ParticipantHandleGenerations : FAITestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);

		UE::Mass::FModuleUnloadParticipantHandle Handle = Ledger.RegisterUnloadParticipant(
			[](UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&) {}, TEXT("LedgerTestGenerationProbe"));
		AITEST_TRUE("A fresh registration is expected to be current", Ledger.IsParticipantRegistrationCurrent(Handle));

		UE::Mass::FModuleElementLedger OtherLedger(UE::Mass::FModuleElementLedger::EMode::Detached);
		AITEST_FALSE("A handle is expected to be current only on the instance that issued it"
			, OtherLedger.IsParticipantRegistrationCurrent(Handle));

		Ledger.Retire();
		// the regression test for the handle-keeps-its-id contract holders lean on: guards that ran on IsValid
		// alone skipped re-registration after a retirement, which is what the currency query exists to fix
		AITEST_TRUE("Retirement is expected to leave the handle looking valid - staleness is the ledger's answer, not the handle's"
			, Handle.IsValid());
		AITEST_FALSE("Retirement is expected to make the registration stale", Ledger.IsParticipantRegistrationCurrent(Handle));

		Ledger.Initialize();
		AITEST_FALSE("Revival is expected to keep the pre-retirement handle stale", Ledger.IsParticipantRegistrationCurrent(Handle));

		Handle.Reset();
		Handle = Ledger.RegisterUnloadParticipant(
			[](UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&) {}, TEXT("LedgerTestGenerationProbe"));
		AITEST_TRUE("A post-revival registration is expected to be current", Ledger.IsParticipantRegistrationCurrent(Handle));

		Ledger.UnregisterUnloadParticipant(Handle);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_ParticipantHandleGenerations, "System.Mass.ModuleElementLedger.ParticipantHandleGenerations");

/**
 * The affected sets a broadcast-built context carries, read through a participant: the unloading packages'
 * recorded element structs, system wrapper structs, and tracked-extension classes land in their sets, the
 * completeness flag is set, and both IsAffected overloads answer for members of the sets. Detached instance driven
 * directly, so the process-wide ledger and its participants are untouched.
 */
struct FLedger_ContextCarriesAffectedSets : FAITestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);
		Ledger.RegisterTrackedBaseClass(UMockAI::StaticClass());

		bool bSawElementStruct = false;
		bool bSawSystemStruct = false;
		bool bSawExtensionClass = false;
		bool bComplete = false;
		bool bStructAffected = false;
		bool bClassAffected = false;
		UE::Mass::FModuleUnloadParticipantHandle Handle = Ledger.RegisterUnloadParticipant(
			[&bSawElementStruct, &bSawSystemStruct, &bSawExtensionClass, &bComplete, &bStructAffected, &bClassAffected]
				(const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext& Context)
			{
				if (Stage != UE::Mass::EModuleUnloadStage::SafePoint)
				{
					return;
				}
				bSawElementStruct = Context.AffectedElementStructs.Contains(FTestFragment_Int::StaticStruct());
				bSawSystemStruct = Context.AffectedSystemStructs.Contains(FMassSystem_TestWorldSubsystem::StaticStruct());
				bSawExtensionClass = Context.AffectedExtensionClasses.Contains(UMockAI::StaticClass());
				bComplete = Context.bAffectedSetsComplete;
				bStructAffected = Context.IsAffected(FTestFragment_Int::StaticStruct());
				bClassAffected = Context.IsAffected(UMockAI::StaticClass());
			}
			, TEXT("LedgerTestContextSetsProbe"));
		AITEST_TRUE("The probe registration is expected to succeed", Handle.IsValid());
		ON_SCOPE_EXIT
		{
			Ledger.UnregisterUnloadParticipant(Handle);
		};

		// one event naming both packages: the Mass types come from this suite's package, the tracked-extension
		// hierarchy from AITestSuite's
		UPackage* SuitePackage = FindPackage(nullptr, TEXT("/Script/MassEntityTestSuite"));
		UPackage* MockPackage = FindPackage(nullptr, TEXT("/Script/AITestSuite"));
		AITEST_NOT_NULL("This suite's script package is expected to be loaded", SuitePackage);
		AITEST_NOT_NULL("AITestSuite's script package is expected to be loaded", MockPackage);
		UPackage* Packages[] = { SuitePackage, MockPackage };
		Ledger.OnModulePackagesUnloaded(Packages);

		AITEST_TRUE("The recorded element struct is expected to land in AffectedElementStructs", bSawElementStruct);
		AITEST_TRUE("The recorded system wrapper struct is expected to land in AffectedSystemStructs", bSawSystemStruct);
		AITEST_TRUE("The tracked base class is expected to land in AffectedExtensionClasses", bSawExtensionClass);
		AITEST_TRUE("Both packages were seen by the backfill, so the sets are expected to be complete", bComplete);
		AITEST_TRUE("IsAffected is expected to answer for a set-member struct", bStructAffected);
		AITEST_TRUE("IsAffected is expected to answer for a set-member class", bClassAffected);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_ContextCarriesAffectedSets, "System.Mass.ModuleElementLedger.ContextCarriesAffectedSets");

/**
 * The ledger's own package arriving in a NESTED unload broadcast must not be lost: the nested call cannot retire
 * the ledger under the sweep that is still running, so the signal is deferred to the owning sweep and honoured on
 * its exit. Detached instance, driven directly, so the process-wide ledger is untouched.
 */
struct FLedger_NestedSelfUnloadRetires : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);

		UPackage* MassCorePackage = FindPackage(nullptr, TEXT("/Script/MassCore"));
		AITEST_NOT_NULL("/Script/MassCore package is expected to be loaded", MassCorePackage);

		UPackage* FakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestNestedSelfUnload"));

		int32 StagesAfterNestedBroadcast = 0;
		bool bNestedBroadcastDone = false;
		bool bSweepingObservedInCallback = false;
		UE::Mass::FModuleUnloadParticipantHandle Handle = Ledger.RegisterUnloadParticipant(
			[&Ledger, &bNestedBroadcastDone, &StagesAfterNestedBroadcast, &bSweepingObservedInCallback, MassCorePackage]
			(const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext&)
			{
				if (Stage == UE::Mass::EModuleUnloadStage::SafePoint && !bNestedBroadcastDone)
				{
					bNestedBroadcastDone = true;
					bSweepingObservedInCallback = Ledger.IsSweeping();
					UPackage* NestedPackages[] = { MassCorePackage };
					Ledger.OnModulePackagesUnloaded(NestedPackages);
				}
				else if (bNestedBroadcastDone)
				{
					++StagesAfterNestedBroadcast;
				}
			}
			, TEXT("LedgerTestNestingParticipant"));
		AITEST_TRUE("Participant registration is expected to succeed", Handle.IsValid());

		// registered past the early returns above: a positive-count expectation left unmatched reports its own error
		// alongside the real failure
		GetTestRunner().AddExpectedMessagePlain(TEXT("never observed registering"), EAutomationExpectedMessageFlags::Contains, 1);
		GetTestRunner().AddExpectedMessagePlain(TEXT("Re-entrant module-unload broadcast"), EAutomationExpectedMessageFlags::Contains, 1);
		// the nested event gets latched for replay, and the retirement that wins over it says so on the way out
		GetTestRunner().AddExpectedMessagePlain(TEXT("still latched; its sweep is lost"), EAutomationExpectedMessageFlags::Contains, 1);

		UPackage* Packages[] = { FakePackage };
		Ledger.OnModulePackagesUnloaded(Packages);

		AITEST_TRUE("The nested broadcast is expected to have run", bNestedBroadcastDone);
		AITEST_TRUE("The ledger is expected to report sweeping from inside a participant callback", bSweepingObservedInCallback);
		AITEST_EQUAL("The outer sweep is expected to finish all its stages before the deferred retirement"
			, StagesAfterNestedBroadcast, static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX) - 1);
		AITEST_TRUE("The deferred self-unload is expected to have retired the ledger on the owning sweep's exit", Ledger.IsRetired());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_NestedSelfUnloadRetires, "System.Mass.ModuleElementLedger.NestedSelfUnloadRetires");

/**
 * Off-game-thread registration, unregistration and queries racing repeated sweeps. Non-deterministic by nature -
 * the assertions are on final-state coherence, and the value is exercising PendingParticipants diversion and the
 * callback lock under real contention. Detached instance; sweeps stay on the game thread per contract.
 */
struct FLedger_ConcurrentRegistrationStress : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		// no ensure is expected anywhere below - the scope exists so that if one ever fires under contention it is
		// attributed to this test instead of silently shifting the process-wide occurrence counts later tests assert on
		UE::Mass::Test::FInProgressTestScope TestScope;
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);

		// a package the ledger has observed registering, so sweeps are ensure-free; a fresh callable registration
		// per sweep keeps it relevant, so every sweep actually runs
		UPackage* StressPackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestStress"));
		const FString StressModuleName = StressPackage->GetName().RightChop(FCString::Strlen(TEXT("/Script/")));
		Ledger.OnCompiledInUObjectsRegistered(FName(*StressModuleName), ECompiledInUObjectsRegisteredStatus::PostCDO);
		AITEST_TRUE("The stress package is expected to be seen", Ledger.HasSeenPackage(StressPackage->GetFName()));

		std::atomic<int32> WorkerInvocations = 0;
		std::atomic<bool> bStop = false;

		constexpr int32 NumWorkers = 4;
		TArray<TFuture<void>> Workers;
		for (int32 WorkerIndex = 0; WorkerIndex < NumWorkers; ++WorkerIndex)
		{
			Workers.Add(Async(EAsyncExecution::Thread, [&Ledger, &WorkerInvocations, &bStop]()
			{
				while (!bStop.load(std::memory_order_relaxed))
				{
					UE::Mass::FModuleUnloadParticipantHandle Handle = Ledger.RegisterUnloadParticipant(
						[&WorkerInvocations](const UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&)
						{
							WorkerInvocations.fetch_add(1, std::memory_order_relaxed);
						}
						, TEXT("LedgerTestStressParticipant"));
					Ledger.HasSeenPackage(TEXT("/Script/MassCore"));
					Ledger.UnregisterUnloadParticipant(Handle);
				}
			}));
		}

		UPackage* Packages[] = { StressPackage };
		constexpr int32 NumSweeps = 50;
		for (int32 SweepIndex = 0; SweepIndex < NumSweeps; ++SweepIndex)
		{
			UE::Mass::FCallableProvenanceHandle ProvenanceHandle = Ledger.RegisterCallableProvenance(StressPackage->GetFName());
			Ledger.OnModulePackagesUnloaded(Packages);
			Ledger.UnregisterCallableProvenance(ProvenanceHandle);
		}

		bStop.store(true, std::memory_order_relaxed);
		for (TFuture<void>& Worker : Workers)
		{
			Worker.Wait();
		}

		// coherence, not counts: every worker participant unregistered itself, so a final sweep drives only the probe
		int32 ProbeInvocations = 0;
		UE::Mass::FModuleUnloadParticipantHandle ProbeHandle = Ledger.RegisterUnloadParticipant(
			[&ProbeInvocations](const UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&)
			{
				++ProbeInvocations;
			}
			, TEXT("LedgerTestStressProbe"));
		UE::Mass::FCallableProvenanceHandle FinalProvenance = Ledger.RegisterCallableProvenance(StressPackage->GetFName());
		const int32 WorkerInvocationsBeforeFinalSweep = WorkerInvocations.load();
		Ledger.OnModulePackagesUnloaded(Packages);

		AITEST_EQUAL("After every worker unregistered, a sweep is expected to drive only the probe participant"
			, ProbeInvocations, static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX));
		AITEST_EQUAL("No worker participant is expected to survive its own unregistration"
			, WorkerInvocations.load(), WorkerInvocationsBeforeFinalSweep);

		Ledger.UnregisterUnloadParticipant(ProbeHandle);
		Ledger.UnregisterCallableProvenance(FinalProvenance);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_ConcurrentRegistrationStress, "System.Mass.ModuleElementLedger.ConcurrentRegistrationStress");

/**
 * The unregistration contract's blocking half: an off-thread unregistration arriving while the sweep is inside a
 * participant callback is expected to block until that callback returns. The callback observes the worker still
 * blocked 100ms after it attempted the unregistration - if the lock were not held, the unregistration would
 * complete in microseconds, so the timing assertion only fails in the direction of a genuinely broken contract.
 */
struct FLedger_UnregistrationBlocksOnExecutingCallback : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);

		std::atomic<bool> bInCallback = false;
		std::atomic<bool> bWorkerTried = false;
		std::atomic<bool> bWorkerDone = false;
		bool bWorkerWasBlocked = false;

		// The lock is not fair, so while the worker's unregistration is blocked the sweep may still win the next
		// stage's acquisition and drive the victim again - the contract is only that no stage runs after the
		// unregistration RETURNS, which is what this flag records.
		bool bVictimRanAfterUnregisterReturned = false;
		UE::Mass::FModuleUnloadParticipantHandle VictimHandle = Ledger.RegisterUnloadParticipant(
			[&bVictimRanAfterUnregisterReturned, &bWorkerDone](const UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&)
			{
				bVictimRanAfterUnregisterReturned |= bWorkerDone.load();
			}
			, TEXT("LedgerTestVictimParticipant"));

		UE::Mass::FModuleUnloadParticipantHandle BlockerHandle = Ledger.RegisterUnloadParticipant(
			[&bInCallback, &bWorkerTried, &bWorkerDone, &bWorkerWasBlocked]
			(const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext&)
			{
				if (Stage != UE::Mass::EModuleUnloadStage::SafePoint)
				{
					return;
				}
				bInCallback.store(true);
				// Wait for the worker to be inside UnregisterUnloadParticipant, then give it time to finish if it
				// were able to - it must not be, the sweep holds the callback lock for this whole callback.
				// This spin deliberately violates the "a participant callback must not block waiting on another
				// thread" contract - it is the only way to observe the blocking from inside; do not copy the
				// pattern. The 5s bound is what keeps a scheduling stall from hanging CI.
				const double WaitStart = FPlatformTime::Seconds();
				while (!bWorkerTried.load() && FPlatformTime::Seconds() - WaitStart < 5.0)
				{
					FPlatformProcess::Sleep(0.001f);
				}
				FPlatformProcess::Sleep(0.1f);
				bWorkerWasBlocked = bWorkerTried.load() && !bWorkerDone.load();
			}
			, TEXT("LedgerTestBlockerParticipant"));

		std::atomic<bool> bWorkerStarted = false;
		TFuture<void> Worker = Async(EAsyncExecution::Thread, [&Ledger, &bWorkerStarted, &bInCallback, &bWorkerTried, &bWorkerDone, &VictimHandle]()
		{
			bWorkerStarted.store(true);
			const double WaitStart = FPlatformTime::Seconds();
			while (!bInCallback.load() && FPlatformTime::Seconds() - WaitStart < 5.0)
			{
				FPlatformProcess::Sleep(0.001f);
			}
			bWorkerTried.store(true);
			Ledger.UnregisterUnloadParticipant(VictimHandle);
			bWorkerDone.store(true);
		});

		// take thread-launch latency out of the callback's bounded wait: the sweep only starts once the worker runs
		const double LaunchWaitStart = FPlatformTime::Seconds();
		while (!bWorkerStarted.load() && FPlatformTime::Seconds() - LaunchWaitStart < 5.0)
		{
			FPlatformProcess::Sleep(0.001f);
		}

		UPackage* FakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestUnregisterBlock"));
		UE::Mass::Test::FInProgressTestScope TestScope;
		GetTestRunner().AddExpectedMessagePlain(TEXT("never observed registering"), EAutomationExpectedMessageFlags::Contains, 1);
#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
		// The blocker callback deliberately overruns the watchdog's budget - that is the mechanism under test.
		// Pinned to the blocker's debug name so an unrelated slow participant cannot consume the expectation; an
		// unrelated overrun then fails as an unmatched warning, which is a diagnosis, not a false pass.
		GetTestRunner().AddExpectedMessagePlain(TEXT("LedgerTestBlockerParticipant took"), EAutomationExpectedMessageFlags::Contains, 1);
		const int32 ContendedCountBefore = Ledger.DebugUnregisterContendedCount.load();
#endif
		UPackage* Packages[] = { FakePackage };
		Ledger.OnModulePackagesUnloaded(Packages);

		Worker.Wait();

		// asserted separately so a starved worker thread names itself instead of accusing the lock
		AITEST_TRUE("The worker is expected to have attempted the unregistration within the callback's wait budget", bWorkerTried.load());
		AITEST_TRUE("The worker's unregistration is expected to have been blocked while the callback executed", bWorkerWasBlocked);
#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
		// The timing flag above can pass vacuously when the worker is descheduled between its store and the lock
		// acquisition; the ledger's contention probe cannot - it only counts an unregistration that actually found
		// the callback lock held.
		AITEST_TRUE("The ledger is expected to have recorded the unregistration as contended"
			, Ledger.DebugUnregisterContendedCount.load() > ContendedCountBefore);
#endif
		AITEST_TRUE("The worker's unregistration is expected to have completed once the sweep released the lock", bWorkerDone.load());
		AITEST_FALSE("The unregistered handle is expected to be reset", VictimHandle.IsValid());
		AITEST_FALSE("The victim must not receive a stage after the unregistration returned", bVictimRanAfterUnregisterReturned);

		Ledger.UnregisterUnloadParticipant(BlockerHandle);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_UnregistrationBlocksOnExecutingCallback, "System.Mass.ModuleElementLedger.UnregistrationBlocksOnExecutingCallback");

/**
 * SafePoint deferral at the ledger level: a participant vetoing at SafePoint stops the whole event - no
 * participant runs any further stage - and FlushDeferredSweep replays the full stage sequence once the veto is
 * lifted. A replay that is vetoed again stays deferred; a flush with nothing latched is a no-op.
 */
struct FLedger_SafePointDeferralAndFlush : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UPackage* FakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestLedgerDeferral"));

		// classification runs once per sweep attempt: the vetoed broadcast, the vetoed replay, the real replay
		GetTestRunner().AddExpectedMessagePlain(TEXT("never observed registering"), EAutomationExpectedMessageFlags::Contains, 3);

		bool bVeto = true;
		TArray<UE::Mass::EModuleUnloadStage> StagesSeen;
		UE::Mass::FModuleUnloadParticipantHandle Handle = MassLedger::RegisterUnloadParticipant(
			[&bVeto, &StagesSeen](const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext& Context)
			{
				StagesSeen.Add(Stage);
				if (Stage == UE::Mass::EModuleUnloadStage::SafePoint && bVeto)
				{
					Context.RequestSweepDeferral();
				}
			}, TEXT("LedgerTestVetoingParticipant"));
		// runs on every exit path, the AITEST early returns included: a participant capturing locals by reference
		// must never outlive this frame on the live ledger, and a latched veto left behind would replay into some
		// later test's boundary flush
		ON_SCOPE_EXIT
		{
			MassLedger::UnregisterUnloadParticipant(Handle);
			bVeto = false;
			MassLedger::FlushDeferredSweep();
		};

		UPackage* Packages[] = { FakePackage };
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(Packages);
		// sampled rather than asserted here, so that all three sweep attempts the expectation above counts have run
		// before any assertion can return
		const TArray<UE::Mass::EModuleUnloadStage> StagesOfVetoedEvent = StagesSeen;

		// a replay that is vetoed again stays deferred
		MassLedger::FlushDeferredSweep();
		const int32 StagesAfterRevetoedReplay = StagesSeen.Num();

		bVeto = false;
		MassLedger::FlushDeferredSweep();

		AITEST_EQUAL("A vetoed event is expected to stop after SafePoint", StagesOfVetoedEvent.Num(), 1);
		AITEST_EQUAL("The one stage that ran is expected to be SafePoint"
			, static_cast<int32>(StagesOfVetoedEvent.Last()), static_cast<int32>(UE::Mass::EModuleUnloadStage::SafePoint));
		AITEST_EQUAL("A re-vetoed replay is expected to stop after SafePoint again", StagesAfterRevetoedReplay, 2);
		constexpr int32 NumStages = static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX);
		AITEST_EQUAL("The lifted veto is expected to let the full stage sequence run", StagesSeen.Num(), 2 + NumStages);
		for (int32 StageIndex = 0; StageIndex < NumStages; ++StageIndex)
		{
			AITEST_EQUAL("The replay is expected to run the stages in order"
				, static_cast<int32>(StagesSeen[2 + StageIndex]), StageIndex);
		}

		// the successful replay consumed the latch; another flush has nothing to do
		MassLedger::FlushDeferredSweep();
		AITEST_EQUAL("A flush with nothing deferred is expected to be a no-op", StagesSeen.Num(), 2 + NumStages);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_SafePointDeferralAndFlush, "System.Mass.ModuleElementLedger.SafePointDeferralAndFlush");

/**
 * The phase coordinator's SafePoint veto end to end: a real, initialized coordinator vetoes an unload broadcast
 * arriving while a phase is in flight - the ledger defers the whole event, so no participant runs past SafePoint -
 * and the phase boundary's implicit FlushDeferredSweep (OnPhaseEndInternal) replays the full sequence with the
 * accumulated packages, all before ExecutePhase returns. Mid-phase state is produced the way it occurs in
 * production - the broadcasts fire from an OnPhaseStart callback, inside a phase driven through TriggerPhase -
 * rather than by poking coordinator internals. Uses the live ledger with the established never-registered-package
 * pattern, so production participants sweep nothing.
 */
struct FPhaseCoordinator_SafePointDefersMidPhaseUnload : FLedgerFakePackageTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UPackage* FakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestSafePointDeferral"));
		UPackage* SecondFakePackage = CreateNeverRegisteredPackage(TEXT("/Script/MassLedgerTestSafePointDeferralSecond"));

		// one classification per sweep attempt: two vetoed broadcasts plus the boundary replay
		GetTestRunner().AddExpectedMessagePlain(TEXT("never observed registering"), EAutomationExpectedMessageFlags::Contains, 3);

		int32 NumStagesSeen = 0;
		bool bReplaySawBothPackages = false;
		UE::Mass::FModuleUnloadParticipantHandle ProbeHandle = MassLedger::RegisterUnloadParticipant(
			[&NumStagesSeen, &bReplaySawBothPackages, FakePackage, SecondFakePackage]
				(const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext& Context)
			{
				++NumStagesSeen;
				if (Stage == UE::Mass::EModuleUnloadStage::InstanceData)
				{
					bReplaySawBothPackages = Context.IsUnloading(FakePackage->GetFName())
						&& Context.IsUnloading(SecondFakePackage->GetFName());
				}
			}, TEXT("LedgerTestDeferralProbe"));

		UObject* Owner = NewObject<UMassTestWorldSubsystem>(GetTransientPackage());
		AddAutoDestroyObject(*Owner);

		// world-owned like FExecutionTestBase's manager: the editor's Mass debugger reacts to PostInitialize's
		// provider registrations and expects a world-resolvable environment
		TSharedRef<FMassEntityManager> EntityManager = MakeShareable(new FMassEntityManager(FAITestHelpers::GetWorld()));
		EntityManager->SetDebugName(TEXT("LedgerSafePointTest"));
		FMassEntityManagerStorageInitParams InitializationParams;
#if WITH_MASS_CONCURRENT_RESERVE
		InitializationParams.Emplace<FMassEntityManager_InitParams_Concurrent>();
#else
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		InitializationParams.Emplace<FMassEntityManager_InitParams_SingleThreaded>();
PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif // WITH_MASS_CONCURRENT_RESERVE
		EntityManager->Initialize(InitializationParams);
		EntityManager->PostInitialize();

		UE::Mass::Testing::FMassTestProcessingPhaseManager PhaseManager;
		// Runs on every exit path, the AITEST early returns included, and before PhaseManager's destructor: the
		// probe captures locals by reference and must never outlive this frame on the live ledger, and a latched
		// veto left behind would replay into some later test's boundary flush - the Deinitialize calls are what
		// drain it while there is still a quiescent coordinator to run the replay.
		ON_SCOPE_EXIT
		{
			MassLedger::UnregisterUnloadParticipant(ProbeHandle);
			PhaseManager.Deinitialize();
			EntityManager->Deinitialize();
		};
		// one config per phase: the prune loop ensures on a config index per EMassProcessingPhase entry
		TArray<FMassProcessingPhaseConfig> PhaseConfigs;
		PhaseConfigs.AddDefaulted(static_cast<int32>(EMassProcessingPhase::MAX));
		PhaseManager.Initialize(*Owner, PhaseConfigs);
		PhaseManager.Start(EntityManager);

		// Mid-phase from inside the phase: OnPhaseStartInternal sets CurrentPhaseIndex before the OnPhaseStart
		// broadcast, so the coordinator's SafePoint veto window is open here and must stop each event for every
		// participant, this probe included.
		int32 NumStagesSeenMidPhase = -1;
		int32 NumStagesSeenAfterSecondEvent = -1;
		PhaseManager.GetOnPhaseStart(EMassProcessingPhase::PrePhysics).AddLambda(
			[&NumStagesSeen, &NumStagesSeenMidPhase, &NumStagesSeenAfterSecondEvent, FakePackage, SecondFakePackage](const float)
			{
				UPackage* Packages[] = { FakePackage };
				FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(Packages);
				NumStagesSeenMidPhase = NumStagesSeen;

				// a second broadcast while still mid-phase accumulates instead of losing either event
				UPackage* SecondPackages[] = { SecondFakePackage };
				FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(SecondPackages);
				NumStagesSeenAfterSecondEvent = NumStagesSeen;
			});

		// The phase is empty, so every execution branch completes synchronously and the boundary replay has run by
		// the time TriggerPhase returns. The completion event is dispatched manually since no tick task owns it.
		const FGraphEventRef CompletionEvent = FGraphEvent::CreateGraphEvent();
		PhaseManager.TriggerPhase(EMassProcessingPhase::PrePhysics, /*DeltaTime=*/0.f, CompletionEvent);
		CompletionEvent->DispatchSubsequents();

		AITEST_EQUAL("A mid-phase unload is expected to stop after SafePoint", NumStagesSeenMidPhase, 1);
		AITEST_EQUAL("A second mid-phase unload is expected to stop after SafePoint too", NumStagesSeenAfterSecondEvent, 2);

		constexpr int32 NumStages = static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX);
		AITEST_EQUAL("The phase boundary is expected to have replayed the full stage sequence", NumStagesSeen, 2 + NumStages);
		AITEST_TRUE("The replayed context is expected to carry both accumulated packages", bReplaySawBothPackages);

		// nothing left: later boundary flushes (the coordinator's own Deinitialize among them) find an empty latch
		MassLedger::FlushDeferredSweep();
		AITEST_EQUAL("A flush with nothing deferred is expected to be a no-op", NumStagesSeen, 2 + NumStages);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FPhaseCoordinator_SafePointDefersMidPhaseUnload
	, "System.Mass.ModuleElementLedger.PhaseCoordinatorSafePointDefersMidPhaseUnload");

/**
 * The observer manager does not veto unload events - only its own pipeline prune parks, applied at the notification's end.
 * The staged event's deferral belongs to the entity manager's InstanceData participant instead:
 * a broadcast during a processing scope, or from inside an observer notification (observer execution opens one),
 * stops at SafePoint and the full stage sequence replays at the next FlushDeferredSweep.
 * The notification gate's discriminator is pinned through the debug accessor.
 */
struct FLedger_ObserverParksInsteadOfVetoing : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;
		UPackage* SacrificialPackage = FindPackage(nullptr, TEXT("/Script/AITestSuite"));
		AITEST_NOT_NULL("The sacrificial package is expected to be loaded", SacrificialPackage);
		AITEST_TRUE("The sacrificial package must define no USubsystem and no FMassSystem wrapper (see IsPackageSafeToBroadcastUnloadFor)"
			, IsPackageSafeToBroadcastUnloadFor(SacrificialPackage));
		UPackage* Packages[] = { SacrificialPackage };

#if WITH_MASSENTITY_DEBUG
		{
			// the discriminator: a processing scope with no notification in flight must not read as one
			FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager->NewProcessingScope();
			AITEST_TRUE("The processing scope is expected to report processing", EntityManager->IsProcessing());
			AITEST_EQUAL("A processing scope alone is expected to leave the notification gate untripped"
				, EntityManager->GetObserverManager().DebugGetNotificationsInFlightCount(), 0);
		}
#endif // WITH_MASSENTITY_DEBUG

		int32 StagesSeen = 0;
		UE::Mass::FModuleUnloadParticipantHandle ProbeHandle = MassLedger::RegisterUnloadParticipant(
			[&StagesSeen](const UE::Mass::EModuleUnloadStage, const UE::Mass::FModuleUnloadContext&)
			{
				++StagesSeen;
			}
			, TEXT("LedgerTestObserverVetoProbe"));
		AITEST_TRUE("The probe registration is expected to succeed", ProbeHandle.IsValid());
		ON_SCOPE_EXIT
		{
			MassLedger::UnregisterUnloadParticipant(ProbeHandle);
			// a latched veto left behind would replay into some later test's flush, and a tracked-class
			// registration left behind would linger process-globally; the flush and the conditional broadcast
			// mirror TrackedBaseClass::Reset for the failure paths
			MassLedger::FlushDeferredSweep();
			if (MassLedger::IsPackageMassRelevant(TEXT("/Script/AITestSuite")))
			{
				UPackage* CleanupPackages[] = { FindPackage(nullptr, TEXT("/Script/AITestSuite")) };
				if (CleanupPackages[0])
				{
					FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(CleanupPackages);
				}
			}
		};

		constexpr int32 NumStages = static_cast<int32>(UE::Mass::EModuleUnloadStage::MAX);

		// the sacrificial package is Mass-free on its own; the tracked hierarchy is what makes its unloads sweep
		MassLedger::RegisterTrackedBaseClass(UMockAI::StaticClass());
		{
			// processing open, no notification in flight: the entity manager's participant defers the event at SafePoint
			FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager->NewProcessingScope();
			AITEST_TRUE("The processing scope is expected to report processing", EntityManager->IsProcessing());
			FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(Packages);
		}
		AITEST_EQUAL("A broadcast during processing is expected to stop at SafePoint - the entity manager's participant defers it"
			, StagesSeen, 1);
		MassLedger::FlushDeferredSweep();
		AITEST_EQUAL("The deferred sweep is expected to replay every stage at the flush", StagesSeen, 1 + NumStages);

		// the sweep pruned the tracked class along with the package record; re-arm for the second leg
		MassLedger::RegisterTrackedBaseClass(UMockAI::StaticClass());

		// a broadcast from inside an observer callback: the observer manager's own prune parks rather than vetoing,
		// while the staged event defers at SafePoint - observer execution opens a processing scope
		UMassTestProcessorBase* BroadcastingObserver = NewTestProcessor<UMassTestProcessorBase>(EntityManager);
		bool bObserverRan = false;
		bool bGateTrippedInObserver = false;
		BroadcastingObserver->ExecutionFunction
			= [&bObserverRan, &bGateTrippedInObserver, &Packages](FMassEntityManager& InEntityManager, FMassExecutionContext&)
		{
			bObserverRan = true;
#if WITH_MASSENTITY_DEBUG
			bGateTrippedInObserver = InEntityManager.GetObserverManager().DebugGetNotificationsInFlightCount() > 0;
#endif // WITH_MASSENTITY_DEBUG
			FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Broadcast(Packages);
		};
		EntityManager->GetObserverManager().AddObserverInstance(FTestFragment_Float::StaticStruct()
			, EMassObservedOperationFlags::AddElement, BroadcastingObserver);

		const FMassEntityHandle Entity = EntityManager->CreateEntity(EmptyArchetype);
		EntityManager->AddFragmentToEntity(Entity, FTestFragment_Float::StaticStruct());
		AITEST_TRUE("The broadcasting observer is expected to have run", bObserverRan);
#if WITH_MASSENTITY_DEBUG
		AITEST_TRUE("The notification gate is expected to be tripped inside the observer callback", bGateTrippedInObserver);
#endif // WITH_MASSENTITY_DEBUG
		AITEST_EQUAL("A broadcast from inside an observer notification is expected to stop at SafePoint"
			, StagesSeen, 2 + NumStages);
		MassLedger::FlushDeferredSweep();
		AITEST_EQUAL("The flush is expected to replay the second deferred event in full", StagesSeen, 2 + 2 * NumStages);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_ObserverParksInsteadOfVetoing, "System.Mass.ModuleElementLedger.ObserverParksInsteadOfVetoing");

#if UE_WITH_MASS_TYPE_LEDGER_DEBUG

/**
 * The bounded retry in ProcessScriptPackage, triggered deterministically: the debug hook fires in the exact
 * window between the enumeration and the locked store, changes the tracked-class filter, and the store must
 * detect the stale snapshot and re-enumerate. Two hook invocations prove two enumeration passes.
 */
struct FLedger_TrackedBaseClassRetryOnFilterChange : FAITestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);

		UPackage* SubclassPackage = UMassSettings::StaticClass()->GetPackage();
		const FName SubclassModuleName(*FPackageName::GetShortName(SubclassPackage->GetFName()));
		AITEST_FALSE("The subclass package is expected to start out not Mass-relevant", Ledger.IsPackageMassRelevant(SubclassPackage->GetFName()));

		int32 HookInvocations = 0;
		bool bFilterChanged = false;
		Ledger.DebugProcessScriptPackagePreStoreHook = [&Ledger, &HookInvocations, &bFilterChanged]()
		{
			++HookInvocations;
			if (!bFilterChanged)
			{
				bFilterChanged = true;
				Ledger.RegisterTrackedBaseClass(UDeveloperSettings::StaticClass());
			}
		};

		Ledger.OnCompiledInUObjectsRegistered(SubclassModuleName, ECompiledInUObjectsRegisteredStatus::PostCDO);

		AITEST_EQUAL("The stale snapshot is expected to have forced a second enumeration pass", HookInvocations, 2);
		AITEST_TRUE("The retried enumeration is expected to attribute the newly tracked base's subclasses"
			, Ledger.IsPackageMassRelevant(SubclassPackage->GetFName()));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_TrackedBaseClassRetryOnFilterChange, "System.Mass.ModuleElementLedger.TrackedBaseClassRetryOnFilterChange");

/**
 * TryGet-based passive calls racing retire/revive cycles on the live singleton. FScopedLedgerSwap stashes the
 * production instance for the duration, so the churn runs on fresh instances the registration calls create and
 * the production participants never notice. Assertions are on coherence, not on interleavings - the value is
 * running the retirement transitions under real concurrent readers.
 */
struct FLedger_QueriesRaceRetirement : FAITestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::FScopedLedgerSwap LedgerSwap;

		std::atomic<bool> bStop = false;
		constexpr int32 NumWorkers = 3;
		TArray<TFuture<void>> Workers;
		for (int32 WorkerIndex = 0; WorkerIndex < NumWorkers; ++WorkerIndex)
		{
			Workers.Add(Async(EAsyncExecution::Thread, [&bStop]()
			{
				while (!bStop.load(std::memory_order_relaxed))
				{
					// passive by contract: safe from any thread against any lifetime state
					MassLedger::HasSeenPackage(TEXT("/Script/MassCore"));
					MassLedger::IsPackageMassRelevant(TEXT("/Script/MassCore"));
				}
			}));
		}

		// game thread: churn the lifetime the workers are racing
		constexpr int32 NumCycles = 25;
		for (int32 Cycle = 0; Cycle < NumCycles; ++Cycle)
		{
			// creates on the first cycle, revives on every later one; both are game-thread paths
			UE::Mass::FCallableProvenanceHandle Handle = MassLedger::RegisterCallableProvenance(TEXT("/Script/MassLedgerRaceProbe"));
			MassLedger::UnregisterCallableProvenance(Handle);
			UE::Mass::FModuleElementLedger::RetireInstance();
		}

		bStop.store(true, std::memory_order_relaxed);
		for (TFuture<void>& Worker : Workers)
		{
			Worker.Wait();
		}

		// coherence: a fresh registration works and the provenance is intact after the final revival
		UE::Mass::FCallableProvenanceHandle FinalHandle = MassLedger::RegisterCallableProvenance(TEXT("/Script/MassLedgerRaceProbe"));
		AITEST_TRUE("Registration after the churn is expected to succeed", FinalHandle.IsValid());
		AITEST_TRUE("The revived ledger is expected to have rebuilt its provenance", MassLedger::HasSeenPackage(TEXT("/Script/MassCore")));
		MassLedger::UnregisterCallableProvenance(FinalHandle);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_QueriesRaceRetirement, "System.Mass.ModuleElementLedger.QueriesRaceRetirement");

#endif // UE_WITH_MASS_TYPE_LEDGER_DEBUG

namespace UnloadingModule = UE::Mass::Test::UnloadingModule;

/**
 * Base for tests simulating the unload of MassUnloadingTestModule. Loads the module on demand and re-broadcasts
 * its registration so the ledger's provenance record exists even if an earlier unload-simulating test dropped it.
 * Absence of the module fails the test: it is a declared dependency of this suite, so a binary without it is broken.
 */
struct FLedgerUnloadingModuleTestBase : FEntityTestBase
{
	UPackage* ModulePackage = nullptr;

	bool SetUpUnloadingModule()
	{
		// absence is a broken binary, not a skip: the module is a declared dependency of this test suite
		AITEST_TRUE("MassUnloadingTestModule is expected to be present - it is a declared dependency of this suite"
			, FModuleManager::Get().ModuleExists(*UnloadingModule::ModuleName.ToString()));

		AITEST_NOT_NULL("MassUnloadingTestModule is expected to load", UnloadingModule::LoadTestTypesModule());
		UnloadingModule::BroadcastRegisteredFor(UnloadingModule::ModuleName);

		ModulePackage = FindPackage(nullptr, UnloadingModule::ScriptPackagePath);
		AITEST_NOT_NULL("MassUnloadingTestModule's script package is expected to exist", ModulePackage);
		return true;
	}
};

/**
 * Cross-module observer, direction one: the module defining the OBSERVED struct goes away while the observer
 * processor's module survives. The whole pipeline entry keyed by the dying struct is expected to be removed.
 */
struct FLedger_ObserverSweep_DeadObservedStruct : FLedgerUnloadingModuleTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpUnloadingModule() == false)
		{
			return false;
		}

		const UScriptStruct* ModuleFragment = FindObject<UScriptStruct>(ModulePackage, TEXT("MassUnloadingTestFragment_Int"));
		AITEST_NOT_NULL("The module's fragment type is expected to be reachable", ModuleFragment);

		FMassObserverManager& ObserverManager = EntityManager->GetObserverManager();
		UMassTestProcessorBase* SurvivingClassObserver = NewTestProcessor<UMassTestProcessorBase>(EntityManager);
		ObserverManager.AddObserverInstance(ModuleFragment, EMassObservedOperationFlags::AddElement, SurvivingClassObserver);

		FMassElementBitSet ObservedBitSet;
		ObservedBitSet.Add(ModuleFragment);
		AITEST_TRUE("The module's fragment is expected to be observed before the unload"
			, ObserverManager.HasObserversForBitSet(ObservedBitSet, EMassObservedOperation::AddElement));

		// No IsPackageSafeToBroadcastUnloadFor premise here: the fodder module is the sanctioned sacrifice - this
		// test consumes its element struct as the observed type, and the assert below bounds the exemption to the
		// sanctioned system types instead.
		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());
		AITEST_TRUE("The unload broadcast is expected to be dispatched", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));

		AITEST_FALSE("Observers keyed by the unloaded module's fragment are expected to be removed"
			, ObserverManager.HasObserversForBitSet(ObservedBitSet, EMassObservedOperation::AddElement));

#if WITH_MASSENTITY_DEBUG
		TArray<const UMassProcessor*> RemainingProcessors;
		ObserverManager.DebugGatherUniqueProcessors(RemainingProcessors);
		AITEST_FALSE("The observer instance is expected to be gone from the pipelines even though its class survives"
			, RemainingProcessors.Contains(SurvivingClassObserver));
#endif // WITH_MASSENTITY_DEBUG

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_ObserverSweep_DeadObservedStruct, "System.Mass.ModuleElementLedger.ObserverSweep.DeadObservedStruct");

/**
 * An unload arriving under an active observer lock: the observed-type bit clears immediately (readers stop
 * selecting the dying type while the lock is still held), a notification already buffered for the dying type is
 * skipped by the lock-release replay's re-intersect so it never executes its observer, and the pipeline prune -
 * parked for the lock's release - has applied by the time the release returns.
 */
struct FLedger_ObserverSweep_ParkedUnderLock : FLedgerUnloadingModuleTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpUnloadingModule() == false)
		{
			return false;
		}

		const UScriptStruct* ModuleFragment = FindObject<UScriptStruct>(ModulePackage, TEXT("MassUnloadingTestFragment_Int"));
		AITEST_NOT_NULL("The module's fragment type is expected to be reachable", ModuleFragment);

		// the final assertion relies on the sweep destroying emptied entities
		IConsoleVariable* DestroyEmptiedCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.ModuleUnload.DestroyEmptiedEntities"));
		AITEST_NOT_NULL("The DestroyEmptiedEntities console variable is expected to exist", DestroyEmptiedCVar);
		const bool bSavedDestroyEmptied = DestroyEmptiedCVar->GetBool();
		DestroyEmptiedCVar->Set(true);
		ON_SCOPE_EXIT
		{
			DestroyEmptiedCVar->Set(bSavedDestroyEmptied);
		};
		AITEST_TRUE("The DestroyEmptiedEntities console variable is expected to accept the override", DestroyEmptiedCVar->GetBool());

		FMassObserverManager& ObserverManager = EntityManager->GetObserverManager();
		UMassTestProcessorBase* DyingTypeObserver = NewTestProcessor<UMassTestProcessorBase>(EntityManager);
		bool bObserverExecuted = false;
		DyingTypeObserver->ExecutionFunction = [&bObserverExecuted](FMassEntityManager&, FMassExecutionContext&)
		{
			bObserverExecuted = true;
		};
		ObserverManager.AddObserverInstance(ModuleFragment, EMassObservedOperationFlags::AddElement, DyingTypeObserver);

		FMassElementBitSet ObservedBitSet;
		ObservedBitSet.Add(ModuleFragment);
		AITEST_TRUE("The module's fragment is expected to be observed before the unload"
			, ObserverManager.HasObserversForBitSet(ObservedBitSet, EMassObservedOperation::AddElement));

		const FMassEntityHandle Entity = EntityManager->CreateEntity(EmptyArchetype);
		{
			// a plain observer lock, not a creation context: composition changes under a creation context take the
			// MarkDirty early-return and buffer nothing, so only this route produces the buffered AddElement
			// snapshot the replay must skip
			TSharedRef<UE::Mass::ObserverManager::FObserverLock> ObserversLock = EntityManager->GetOrMakeObserversLock();

			// buffered under the lock, before the unload: its snapshot carries the dying type's bit - and nothing
			// else, so its live re-intersect computes empty and the release replay must skip it rather than walk
			// an empty type set
			EntityManager->AddFragmentToEntity(Entity, ModuleFragment);

			// No IsPackageSafeToBroadcastUnloadFor premise here: the fodder module is the sanctioned sacrifice -
			// this test consumes its element struct as the observed type, and the assert below bounds the
			// exemption to the sanctioned system types instead.
			AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
				, FodderPackageSystemTypesAreSanctioned());
			AITEST_TRUE("The unload broadcast is expected to be dispatched", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));

			// the eager half: readers stop selecting the dying type while the lock is still held
			AITEST_FALSE("The dying type's observed bit is expected to be cleared while the lock is still active"
				, ObserverManager.HasObserversForBitSet(ObservedBitSet, EMassObservedOperation::AddElement));
		}
		// the lock released above: the buffered replay ran, and the parked prune applied at the quiet point

		AITEST_FALSE("The buffered notification for the dying type is expected to never execute its observer", bObserverExecuted);
#if WITH_MASSENTITY_DEBUG
		TArray<const UMassProcessor*> RemainingProcessors;
		ObserverManager.DebugGatherUniqueProcessors(RemainingProcessors);
		AITEST_FALSE("The parked prune is expected to have removed the dying type's pipeline by the time the lock release returns"
			, RemainingProcessors.Contains(DyingTypeObserver));
#endif // WITH_MASSENTITY_DEBUG

		// the entity carried nothing but the dying module's fragment, so the entity manager's InstanceData sweep
		// destroyed it during the broadcast - under the removal-delivering lock, which is exactly the regime the
		// sweep's SafePoint gate admits
		AITEST_FALSE("The fully-dying entity is expected to have been destroyed by the InstanceData sweep"
			, EntityManager->IsEntityActive(Entity));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_ObserverSweep_ParkedUnderLock, "System.Mass.ModuleElementLedger.ObserverSweep.ParkedUnderLock");

/**
 * The deadline-shaped apply: a parked sweep applied while the observer lock is STILL held. A surviving type
 * observed solely by a dying-class observer has its entry pruned empty and removed mid-lock, and a notification
 * buffered for that type before the sweep must be skipped by the release replay, not walked into the removed
 * entry. DebugApplyParkedUnloadSweep is exactly what the ledger's pre-GC deadline callback runs after its ensure;
 * the ledger-to-deadline wiring itself is pinned by ManifestTest.ParkedWorkDeadlines.
 */
#if WITH_MASSENTITY_DEBUG
struct FLedger_ObserverSweep_DeadlineAppliesUnderLock : FLedgerUnloadingModuleTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpUnloadingModule() == false)
		{
			return false;
		}

		UClass* DyingObserverClass = FindObject<UClass>(ModulePackage, TEXT("MassUnloadingTestDynamicProcessor"));
		AITEST_NOT_NULL("The module's processor class is expected to be reachable", DyingObserverClass);

		FMassObserverManager& ObserverManager = EntityManager->GetObserverManager();
		UMassProcessor* DyingObserver = NewObject<UMassProcessor>(GetTransientPackage(), DyingObserverClass);
		ObserverManager.AddObserverInstance(FTestFragment_Float::StaticStruct(), EMassObservedOperationFlags::AddElement, DyingObserver);

		FMassElementBitSet ObservedBitSet;
		ObservedBitSet.Add(FTestFragment_Float::StaticStruct());
		AITEST_TRUE("The surviving type is expected to be observed before the unload"
			, ObserverManager.HasObserversForBitSet(ObservedBitSet, EMassObservedOperation::AddElement));

		const FMassEntityHandle Entity = EntityManager->CreateEntity(EmptyArchetype);
		{
			TSharedRef<UE::Mass::ObserverManager::FObserverLock> ObserversLock = EntityManager->GetOrMakeObserversLock();

			// buffered before the sweep: the snapshot carries the SURVIVING type's bit, which no broadcast clears
			EntityManager->AddFragmentToEntity(Entity, FTestFragment_Float::StaticStruct());

			AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
				, FodderPackageSystemTypesAreSanctioned());
			AITEST_TRUE("The unload broadcast is expected to be dispatched", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));

			// the deadline-shaped apply, mid-lock: prunes the dying observer, empties the surviving type's
			// pipeline, and removes its entry and bit while the buffered notification still references the type
			ObserverManager.DebugApplyParkedUnloadSweep();
			AITEST_FALSE("The surviving type's entry is expected to be gone once its only observer died"
				, ObserverManager.HasObserversForBitSet(ObservedBitSet, EMassObservedOperation::AddElement));
		}
		// the lock released above: the replay must skip the pruned type instead of walking its removed entry

		TArray<const UMassProcessor*> RemainingProcessors;
		ObserverManager.DebugGatherUniqueProcessors(RemainingProcessors);
		AITEST_FALSE("The dying observer is expected to be gone from the pipelines", RemainingProcessors.Contains(DyingObserver));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_ObserverSweep_DeadlineAppliesUnderLock, "System.Mass.ModuleElementLedger.ObserverSweep.DeadlineAppliesUnderLock");
#endif // WITH_MASSENTITY_DEBUG

/**
 * The notification-end quiet point: a broadcast from inside an observer's Execute parks the prune, and the parked
 * sweep has applied by the time the outermost notification returns - pinned on a dying-class observer of an
 * untouched type, so nothing but the quiet-point apply can explain its removal.
 */
struct FLedger_ObserverSweep_ParkedDuringNotificationApplies : FLedgerUnloadingModuleTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpUnloadingModule() == false)
		{
			return false;
		}

		UClass* DyingObserverClass = FindObject<UClass>(ModulePackage, TEXT("MassUnloadingTestDynamicProcessor"));
		AITEST_NOT_NULL("The module's processor class is expected to be reachable", DyingObserverClass);

		FMassObserverManager& ObserverManager = EntityManager->GetObserverManager();
		UMassProcessor* DyingObserver = NewObject<UMassProcessor>(GetTransientPackage(), DyingObserverClass);
		ObserverManager.AddObserverInstance(FTestFragment_Int::StaticStruct(), EMassObservedOperationFlags::AddElement, DyingObserver);

		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());

		bool bBroadcastDispatched = false;
		UMassTestProcessorBase* BroadcastingObserver = NewTestProcessor<UMassTestProcessorBase>(EntityManager);
		BroadcastingObserver->ExecutionFunction = [&bBroadcastDispatched](FMassEntityManager&, FMassExecutionContext&)
		{
			bBroadcastDispatched = UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath));
		};
		ObserverManager.AddObserverInstance(FTestFragment_Float::StaticStruct(), EMassObservedOperationFlags::AddElement, BroadcastingObserver);

		const FMassEntityHandle Entity = EntityManager->CreateEntity(EmptyArchetype);
		EntityManager->AddFragmentToEntity(Entity, FTestFragment_Float::StaticStruct());
		AITEST_TRUE("The broadcast is expected to have been dispatched from inside the observer", bBroadcastDispatched);

		FMassElementBitSet ObservedBitSet;
		ObservedBitSet.Add(FTestFragment_Int::StaticStruct());
		AITEST_FALSE("The dying observer's entry is expected to be gone once the notification returned"
			, ObserverManager.HasObserversForBitSet(ObservedBitSet, EMassObservedOperation::AddElement));
#if WITH_MASSENTITY_DEBUG
		TArray<const UMassProcessor*> RemainingProcessors;
		ObserverManager.DebugGatherUniqueProcessors(RemainingProcessors);
		AITEST_FALSE("The parked prune is expected to have applied at the notification's end", RemainingProcessors.Contains(DyingObserver));
#endif // WITH_MASSENTITY_DEBUG

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_ObserverSweep_ParkedDuringNotificationApplies
	, "System.Mass.ModuleElementLedger.ObserverSweep.ParkedDuringNotificationApplies");

/**
 * The per-manager type sweep, end to end: RegisterBuiltInTypes registers each FTypeManager as a TypeInvalidation
 * participant, so a broadcast prunes a live entity manager's registered types with no caller in between.
 */
struct FLedger_TypeManagerInstanceSweep : FLedgerUnloadingModuleTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpUnloadingModule() == false)
		{
			return false;
		}
		const UScriptStruct* SharedFragment = FindObject<UScriptStruct>(ModulePackage, TEXT("MassUnloadingTestSharedFragment"));
		AITEST_NOT_NULL("The module's shared fragment type is expected to be reachable", SharedFragment);

		UE::Mass::FTypeManager& TypeManager = EntityManager->GetTypeManager();
		TypeManager.RegisterType(SharedFragment, UE::Mass::FSharedFragmentTypeTraits());
		AITEST_NOT_NULL("The dying type is expected to be registered before the unload"
			, TypeManager.GetTypeInfo(TObjectKey<const UStruct>(SharedFragment)));

		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());
		AITEST_TRUE("The unload broadcast is expected to be dispatched", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));

		AITEST_NULL("The dying type's entry is expected to be gone by the time the broadcast returns"
			, TypeManager.GetTypeInfo(TObjectKey<const UStruct>(SharedFragment)));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_TypeManagerInstanceSweep, "System.Mass.ModuleElementLedger.TypeManagerInstanceSweep");

/**
 * The settings adoption: UMassEntitySettings' manifest participant applies during the broadcast - the dying
 * class's CDO leaves the global list and only the phase configs that carried it, and a CDO the settings rooted
 * (BuildProcessorList's disregard-for-GC path) is unrooted so the collection can take it.
 */
struct FLedger_SettingsSweep_DeadProcessorCDO : FLedgerUnloadingModuleTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpUnloadingModule() == false)
		{
			return false;
		}

		UClass* DyingClass = FindObject<UClass>(ModulePackage, TEXT("MassUnloadingTestDynamicProcessor"));
		AITEST_NOT_NULL("The module's processor class is expected to be reachable", DyingClass);
		UMassProcessor* DyingCDO = GetMutableDefault<UMassProcessor>(DyingClass);
		AITEST_NOT_NULL("The dying class's CDO is expected to be reachable", DyingCDO);

		UMassEntitySettings* Settings = GetMutableDefault<UMassEntitySettings>();
		// the sweep drops every listed processor of the package: the list may already hold some, and the settings may track roots on their CDOs
		ForEachObjectWithPackage(ModulePackage, [Settings](UObject* Object)
			{
				if (const UClass* Class = Cast<UClass>(Object); Class && Class->IsChildOf(UMassProcessor::StaticClass()))
				{
					FMassEntitySettingsTestAccess::ForgetProcessorClass(*Settings, Class);
				}
				return true;
			}, EGetObjectsFlags::None);
		constexpr int32 TouchedPhaseIndex = 0;
		constexpr int32 UntouchedPhaseIndex = 1;
		const int32 InitialGlobalNum = Settings->ProcessorCDOs.Num();
		const int32 InitialPhaseNum = Settings->ProcessingPhasesConfig[TouchedPhaseIndex].ProcessorCDOs.Num();
		const int32 InitialUntouchedPhaseNum = Settings->ProcessingPhasesConfig[UntouchedPhaseIndex].ProcessorCDOs.Num();
#if WITH_EDITOR
		UMassCompositeProcessor* UntouchedPhaseProcessor = Settings->ProcessingPhasesConfig[UntouchedPhaseIndex].PhaseProcessor;
#endif // WITH_EDITOR

		// a root the settings did not take: the engine roots every object the initial load leaves
		const bool bWasRooted = DyingCDO->IsRooted();

		// listed in the global list and one phase, with a root the settings track whatever the CDO's own root state
		Settings->ProcessorCDOs.Add(DyingCDO);
		Settings->ProcessingPhasesConfig[TouchedPhaseIndex].ProcessorCDOs.Add(DyingCDO);
		FMassEntitySettingsTestAccess::AddListedRoot(*Settings, *DyingCDO);
		ON_SCOPE_EXIT
		{
			// the settings CDO is process-global, so an entry the sweep left behind would outlive the test
			Settings->ProcessorCDOs.Remove(DyingCDO);
			Settings->ProcessingPhasesConfig[TouchedPhaseIndex].ProcessorCDOs.Remove(DyingCDO);
			FMassEntitySettingsTestAccess::ReleaseListedRoot(*Settings, *DyingCDO);
			// the root is a flag, so the release above, or the sweep's, also took a root that was there before the test
			if (bWasRooted)
			{
				DyingCDO->AddToRoot();
			}
			else
			{
				DyingCDO->RemoveFromRoot();
			}
		};

		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());
		AITEST_TRUE("The unload broadcast is expected to be dispatched", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));

		AITEST_EQUAL("The dying CDO is expected to be gone from the global processor list"
			, Settings->ProcessorCDOs.Num(), InitialGlobalNum);
		AITEST_FALSE("The global processor list is expected to not contain the dying CDO"
			, Settings->ProcessorCDOs.Contains(DyingCDO));
		AITEST_EQUAL("The touched phase config is expected to have dropped the dying CDO"
			, Settings->ProcessingPhasesConfig[TouchedPhaseIndex].ProcessorCDOs.Num(), InitialPhaseNum);
		AITEST_FALSE("The touched phase config is expected to not contain the dying CDO"
			, Settings->ProcessingPhasesConfig[TouchedPhaseIndex].ProcessorCDOs.Contains(DyingCDO));
		AITEST_EQUAL("A phase that never carried the dying CDO is expected to keep its entries"
			, Settings->ProcessingPhasesConfig[UntouchedPhaseIndex].ProcessorCDOs.Num(), InitialUntouchedPhaseNum);
#if WITH_EDITOR
		AITEST_EQUAL("A phase that never carried the dying CDO is expected to keep its PhaseProcessor instance (no rebuild)"
			, Settings->ProcessingPhasesConfig[UntouchedPhaseIndex].PhaseProcessor.Get(), UntouchedPhaseProcessor);
#endif // WITH_EDITOR
		AITEST_FALSE("The sweep is expected to have unrooted the dying CDO it dropped", DyingCDO->IsRooted());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_SettingsSweep_DeadProcessorCDO, "System.Mass.ModuleElementLedger.SettingsSweep.DeadProcessorCDO");

/**
 * A phase group class from the dying package: the sweep returns PhaseGroupClass to the fallback and rebuilds
 * that phase, so neither the editor-only PhaseProcessor nor a later phase-coordinator descriptor names a class
 * the collection is about to take.
 */
struct FLedger_SettingsSweep_DeadPhaseGroupClass : FLedgerUnloadingModuleTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpUnloadingModule() == false)
		{
			return false;
		}

		UClass* DyingGroupClass = FindObject<UClass>(ModulePackage, TEXT("MassUnloadingTestPhaseGroupProcessor"));
		AITEST_NOT_NULL("The module's phase group class is expected to be reachable", DyingGroupClass);

		UMassEntitySettings* Settings = GetMutableDefault<UMassEntitySettings>();
		constexpr int32 TouchedPhaseIndex = 0;
		constexpr int32 UntouchedPhaseIndex = 1;
		const TSubclassOf<UMassCompositeProcessor> OriginalGroupClass = Settings->ProcessingPhasesConfig[TouchedPhaseIndex].PhaseGroupClass;
		Settings->ProcessingPhasesConfig[TouchedPhaseIndex].PhaseGroupClass = DyingGroupClass;
		ON_SCOPE_EXIT
		{
			// failure-path cleanup: the settings CDO is process-global, so a group class from a dead package would outlive the test
			Settings->ProcessingPhasesConfig[TouchedPhaseIndex].PhaseGroupClass = OriginalGroupClass;
		};
#if WITH_EDITOR
		UMassCompositeProcessor* UntouchedPhaseProcessor = Settings->ProcessingPhasesConfig[UntouchedPhaseIndex].PhaseProcessor;
#endif // WITH_EDITOR

		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());
		AITEST_TRUE("The unload broadcast is expected to be dispatched", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));

		AITEST_EQUAL("The dying group class is expected to have been replaced with the fallback"
			, Settings->ProcessingPhasesConfig[TouchedPhaseIndex].PhaseGroupClass.Get(), UMassCompositeProcessor::StaticClass());
#if WITH_EDITOR
		// the presentation instances exist only where BuildPhase has a body
		if (GIsEditor)
		{
			UMassCompositeProcessor* RebuiltPhaseProcessor = Settings->ProcessingPhasesConfig[TouchedPhaseIndex].PhaseProcessor;
			AITEST_NOT_NULL("The touched phase is expected to have been rebuilt", RebuiltPhaseProcessor);
			AITEST_EQUAL("The rebuilt phase processor is expected to be an instance of the fallback class"
				, RebuiltPhaseProcessor->GetClass(), UMassCompositeProcessor::StaticClass());
			AITEST_EQUAL("A phase whose group class survived is expected to keep its PhaseProcessor instance (no rebuild)"
				, Settings->ProcessingPhasesConfig[UntouchedPhaseIndex].PhaseProcessor.Get(), UntouchedPhaseProcessor);
		}
#endif // WITH_EDITOR

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_SettingsSweep_DeadPhaseGroupClass, "System.Mass.ModuleElementLedger.SettingsSweep.DeadPhaseGroupClass");

#if WITH_MASSENTITY_DEBUG

/**
 * Shared rig for the coordinator's manifest-participant tests: a phase manager driven through TriggerPhase, a
 * dying-class dynamic processor registered and drained into the coordinator's arrays, and the observability
 * helpers. The debug accessors gate the whole family.
 */
struct FCoordinatorSweepTestBase : FLedgerUnloadingModuleTestBase
{
	UClass* DyingClass = nullptr;
	UMassProcessor* DyingProcessor = nullptr;
	FMassEntityHandle FragmentEntity;
	TUniquePtr<UE::Mass::Testing::FMassTestProcessingPhaseManager> PhaseManager;
	bool bSavedFullyParallel = true;

	bool SetUpCoordinatorRig(const EMassProcessingPhase RegistrationPhase)
	{
		// force the single-thread execution branch: it is the one that walks ChildPipeline (the surface these
		// tests assert against, and the null-tolerant Execute path), while the default parallel/queue path
		// dispatches from raw snapshots the sweep does not touch
		if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.FullyParallel")))
		{
			bSavedFullyParallel = CVar->GetBool();
			CVar->Set(false, ECVF_SetByCode);
		}

		if (SetUpUnloadingModule() == false)
		{
			return false;
		}

		DyingClass = FindObject<UClass>(ModulePackage, TEXT("MassUnloadingTestDynamicProcessor"));
		if (DyingClass == nullptr)
		{
			return false;
		}
		DyingProcessor = NewObject<UMassProcessor>(GetTransientPackage(), DyingClass);

		// an archetype the dying processor's query matches - without one the dependency solver prunes the runtime
		// copy out of the pipeline as having nothing to do, and it never reaches ChildPipeline
		const UScriptStruct* ModuleFragment = FindObject<UScriptStruct>(ModulePackage, TEXT("MassUnloadingTestFragment_Int"));
		if (ModuleFragment == nullptr)
		{
			return false;
		}
		FragmentEntity = EntityManager->CreateEntity(EmptyArchetype);
		EntityManager->AddFragmentToEntity(FragmentEntity, ModuleFragment);

		UObject* Owner = NewObject<UMassTestWorldSubsystem>(GetTransientPackage());
		AddAutoDestroyObject(*Owner);
		PhaseManager = MakeUnique<UE::Mass::Testing::FMassTestProcessingPhaseManager>();
		TArray<FMassProcessingPhaseConfig> PhaseConfigs;
		PhaseConfigs.AddDefaulted(static_cast<int32>(EMassProcessingPhase::MAX));
		PhaseManager->Initialize(*Owner, PhaseConfigs);
		PhaseManager->Start(EntityManager.ToSharedRef());

		UE::Mass::FPhaseCoordinator& Coordinator = PhaseManager->GetPhaseCoordinator();
		Coordinator.RegisterDynamicProcessor(*DyingProcessor, Coordinator.GetPhaseHandle(RegistrationPhase));
		// drain the pending registration and build the phase graph so the runtime copy lands in the pipeline
		TriggerPhase(RegistrationPhase);
		return true;
	}

	virtual void TearDown() override
	{
		if (PhaseManager)
		{
			PhaseManager->Deinitialize();
			PhaseManager.Reset();
		}
		if (EntityManager && EntityManager->IsEntityValid(FragmentEntity))
		{
			// a test that broadcast an unload had the entity destroyed by the entity manager's InstanceData sweep
			// (its composition is purely the dying module's fragment), hence the validity guard
			EntityManager->DestroyEntity(FragmentEntity);
		}
		if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.FullyParallel")))
		{
			CVar->Set(bSavedFullyParallel, ECVF_SetByCode);
		}
		FLedgerUnloadingModuleTestBase::TearDown();
	}

	void TriggerPhase(const EMassProcessingPhase Phase)
	{
		const FGraphEventRef TickCompletionEvent = FGraphEvent::CreateGraphEvent();
		const FGraphEventRef PhaseDoneEvent = PhaseManager->TriggerPhase(Phase, /*DeltaTime=*/0.f, TickCompletionEvent);
		TickCompletionEvent->DispatchSubsequents();
		// a non-empty phase can complete asynchronously; the assertions (and TearDown's DestroyEntity) need it done
		if (PhaseDoneEvent.IsValid())
		{
			PhaseDoneEvent->Wait();
		}
	}

	bool DynamicArrayHasDyingProcessor() const
	{
		return PhaseManager->GetPhaseCoordinator().DebugGetDynamicProcessors().Contains(DyingProcessor);
	}

	bool PipelineHasDyingClass(const EMassProcessingPhase Phase) const
	{
		const UE::Mass::FPhaseCoordinator& Coordinator = PhaseManager->GetPhaseCoordinator();
		const UMassCompositeProcessor* PhaseProcessor = Coordinator.GetPhaseProcessor(Coordinator.GetPhaseHandle(Phase));
		if (PhaseProcessor == nullptr)
		{
			return false;
		}
		for (const UMassProcessor* Child : PhaseProcessor->GetChildProcessorsView())
		{
			if (Child && Child->GetClass() == DyingClass)
			{
				return true;
			}
		}
		return false;
	}

	bool PipelineHasNullSlot(const EMassProcessingPhase Phase) const
	{
		const UE::Mass::FPhaseCoordinator& Coordinator = PhaseManager->GetPhaseCoordinator();
		const UMassCompositeProcessor* PhaseProcessor = Coordinator.GetPhaseProcessor(Coordinator.GetPhaseHandle(Phase));
		return PhaseProcessor && PhaseProcessor->GetChildProcessorsView().Contains(nullptr);
	}
};

/**
 * Quiescent broadcast: the coordinator's manifest participant applies during the broadcast - the dying dynamic
 * processor leaves the registration array and its runtime copy leaves the phase pipeline by removal, no null
 * slot left behind.
 */
struct FPhaseCoordinatorSweep_AppliedWhenQuiescent : FCoordinatorSweepTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpCoordinatorRig(EMassProcessingPhase::PrePhysics) == false)
		{
			return false;
		}
		AITEST_TRUE("The dying dynamic processor is expected to be registered before the unload", DynamicArrayHasDyingProcessor());
		AITEST_TRUE("The dying class's runtime copy is expected to be in the phase pipeline before the unload"
			, PipelineHasDyingClass(EMassProcessingPhase::PrePhysics));

		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());
		AITEST_TRUE("The unload broadcast is expected to be dispatched", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));

		AITEST_FALSE("The dying dynamic processor is expected to be gone by the time the broadcast returns", DynamicArrayHasDyingProcessor());
		AITEST_FALSE("The dying class's runtime copy is expected to be gone from the phase pipeline"
			, PipelineHasDyingClass(EMassProcessingPhase::PrePhysics));
		AITEST_FALSE("The quiescent prune removes rather than nulls", PipelineHasNullSlot(EMassProcessingPhase::PrePhysics));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FPhaseCoordinatorSweep_AppliedWhenQuiescent, "System.Mass.ModuleElementLedger.PhaseCoordinatorSweep.AppliedWhenQuiescent");

/**
 * Mid-phase broadcast: the coordinator parks - its arrays are untouched while the phase runs - and the parked
 * prune has applied by the time TriggerPhase returns (OnPhaseEndInternal's quiet point, ahead of the boundary
 * replay of the staged event the coordinator's own veto deferred).
 */
struct FPhaseCoordinatorSweep_ParksMidPhaseAppliesAtBoundary : FCoordinatorSweepTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpCoordinatorRig(EMassProcessingPhase::PrePhysics) == false)
		{
			return false;
		}
		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());

		bool bBroadcastDispatched = false;
		bool bStillRegisteredMidPhase = false;
		bool bPipelineStillPopulatedMidPhase = false;
		PhaseManager->GetOnPhaseStart(EMassProcessingPhase::PrePhysics).AddLambda(
			[this, &bBroadcastDispatched, &bStillRegisteredMidPhase, &bPipelineStillPopulatedMidPhase](const float)
			{
				bBroadcastDispatched = UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath));
				bStillRegisteredMidPhase = DynamicArrayHasDyingProcessor();
				bPipelineStillPopulatedMidPhase = PipelineHasDyingClass(EMassProcessingPhase::PrePhysics);
			});
		TriggerPhase(EMassProcessingPhase::PrePhysics);

		AITEST_TRUE("The broadcast is expected to have been dispatched from inside the phase", bBroadcastDispatched);
		AITEST_TRUE("The parked coordinator is expected to leave its registration array untouched mid-phase", bStillRegisteredMidPhase);
		AITEST_TRUE("The parked coordinator is expected to leave the phase pipeline untouched mid-phase", bPipelineStillPopulatedMidPhase);
		AITEST_FALSE("The parked prune is expected to have applied by the time the phase returns", DynamicArrayHasDyingProcessor());
		AITEST_FALSE("The dying class's runtime copy is expected to be gone from the phase pipeline"
			, PipelineHasDyingClass(EMassProcessingPhase::PrePhysics));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FPhaseCoordinatorSweep_ParksMidPhaseAppliesAtBoundary
	, "System.Mass.ModuleElementLedger.PhaseCoordinatorSweep.ParksMidPhaseAppliesAtBoundary");

/**
 * The deadline-shaped apply, mid-phase: the parked sweep runs while another phase executes, so the dying class's
 * runtime copy is nulled in place in its (non-executing) phase pipeline rather than removed, and the next run of
 * that phase compacts the slot. DebugApplyParkedUnloadSweep is exactly what the ledger's deadline callback runs
 * after its ensure.
 */
struct FPhaseCoordinatorSweep_DeadlineAppliesMidPhase : FCoordinatorSweepTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpCoordinatorRig(EMassProcessingPhase::PostPhysics) == false)
		{
			return false;
		}
		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());

		bool bBroadcastDispatched = false;
		bool bPrunedMidPhase = false;
		bool bNullSlotMidPhase = false;
		bool bDyingClassGoneMidPhase = false;
		PhaseManager->GetOnPhaseStart(EMassProcessingPhase::PrePhysics).AddLambda(
			[this, &bBroadcastDispatched, &bPrunedMidPhase, &bNullSlotMidPhase, &bDyingClassGoneMidPhase](const float)
			{
				bBroadcastDispatched = UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath));
				PhaseManager->GetPhaseCoordinator().DebugApplyParkedUnloadSweep();
				bPrunedMidPhase = !DynamicArrayHasDyingProcessor();
				bNullSlotMidPhase = PipelineHasNullSlot(EMassProcessingPhase::PostPhysics);
				bDyingClassGoneMidPhase = !PipelineHasDyingClass(EMassProcessingPhase::PostPhysics);
			});
		TriggerPhase(EMassProcessingPhase::PrePhysics);

		AITEST_TRUE("The broadcast is expected to have been dispatched from inside the phase", bBroadcastDispatched);
		AITEST_TRUE("The deadline-shaped apply is expected to prune the registration array mid-phase", bPrunedMidPhase);
		AITEST_TRUE("The mid-phase prune is expected to null the pipeline slot in place", bNullSlotMidPhase);
		AITEST_TRUE("The dying class is expected to be gone from the pipeline mid-phase", bDyingClassGoneMidPhase);

		// the prune dirtied the touched phase's graph; its next run compacts the null slot
		TriggerPhase(EMassProcessingPhase::PostPhysics);
		AITEST_FALSE("The rebuild is expected to compact the nulled slot", PipelineHasNullSlot(EMassProcessingPhase::PostPhysics));
		AITEST_FALSE("The dying class is expected to stay gone", PipelineHasDyingClass(EMassProcessingPhase::PostPhysics));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FPhaseCoordinatorSweep_DeadlineAppliesMidPhase
	, "System.Mass.ModuleElementLedger.PhaseCoordinatorSweep.DeadlineAppliesMidPhase");

/**
 * The deadline-shaped apply nulling the EXECUTING phase's own pipeline: the null lands before the phase's
 * single-thread walk (OnPhaseStart precedes Execute), the walk skips it silently as the sanctioned state, and a
 * surviving processor after it still runs - the scenario null-in-place exists for.
 */
struct FPhaseCoordinatorSweep_DeadlineNullsExecutingPhasePipeline : FCoordinatorSweepTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpCoordinatorRig(EMassProcessingPhase::PrePhysics) == false)
		{
			return false;
		}
		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());

		UE::Mass::FPhaseCoordinator& Coordinator = PhaseManager->GetPhaseCoordinator();
		int32 SurvivorExecutions = 0;
		UMassTestProcessorBase* SurvivingProcessor = NewTestProcessor<UMassTestProcessorBase>(EntityManager);
		SurvivingProcessor->ExecutionFunction = [&SurvivorExecutions](FMassEntityManager&, FMassExecutionContext&)
		{
			++SurvivorExecutions;
		};
		Coordinator.RegisterDynamicProcessor(*SurvivingProcessor, Coordinator.GetPhaseHandle(EMassProcessingPhase::PrePhysics));
		// drain the survivor's registration; the dying copy is already in the pipeline from the rig
		TriggerPhase(EMassProcessingPhase::PrePhysics);
		AITEST_TRUE("The surviving processor is expected to have executed on the drain run", SurvivorExecutions > 0);

		bool bBroadcastDispatched = false;
		bool bNullSlotMidPhase = false;
		const int32 SurvivorExecutionsBeforeNullRun = SurvivorExecutions;
		PhaseManager->GetOnPhaseStart(EMassProcessingPhase::PrePhysics).AddLambda(
			[this, &bBroadcastDispatched, &bNullSlotMidPhase](const float)
			{
				bBroadcastDispatched = UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath));
				PhaseManager->GetPhaseCoordinator().DebugApplyParkedUnloadSweep();
				bNullSlotMidPhase = PipelineHasNullSlot(EMassProcessingPhase::PrePhysics);
			});
		TriggerPhase(EMassProcessingPhase::PrePhysics);

		AITEST_TRUE("The broadcast is expected to have been dispatched from inside the phase", bBroadcastDispatched);
		AITEST_TRUE("The mid-phase prune is expected to null the executing phase's own pipeline slot", bNullSlotMidPhase);
		AITEST_TRUE("The walk is expected to have continued past the null to the surviving processor"
			, SurvivorExecutions > SurvivorExecutionsBeforeNullRun);
		AITEST_FALSE("The dying class is expected to be gone from the pipeline", PipelineHasDyingClass(EMassProcessingPhase::PrePhysics));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FPhaseCoordinatorSweep_DeadlineNullsExecutingPhasePipeline
	, "System.Mass.ModuleElementLedger.PhaseCoordinatorSweep.DeadlineNullsExecutingPhasePipeline");

#endif // WITH_MASSENTITY_DEBUG

/**
 * Cross-module observer, direction two: the module defining the OBSERVER PROCESSOR class goes away while the
 * observed struct's module survives. The dying observer is expected to be pruned from its pipelines; an entry
 * is expected to be dropped only once its pipeline runs empty.
 */
struct FLedger_ObserverSweep_DeadObserverClass : FLedgerUnloadingModuleTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpUnloadingModule() == false)
		{
			return false;
		}

		UClass* DyingObserverClass = FindObject<UClass>(ModulePackage, TEXT("MassUnloadingTestDynamicProcessor"));
		AITEST_NOT_NULL("The module's processor class is expected to be reachable", DyingObserverClass);

		FMassObserverManager& ObserverManager = EntityManager->GetObserverManager();
		UMassProcessor* DyingObserver = NewObject<UMassProcessor>(GetTransientPackage(), DyingObserverClass);
		UMassTestProcessorBase* SurvivingObserver = NewTestProcessor<UMassTestProcessorBase>(EntityManager);

		// FTestFragment_Int is watched by both observers, FTestFragment_Float only by the dying one
		ObserverManager.AddObserverInstance(FTestFragment_Int::StaticStruct(), EMassObservedOperationFlags::AddElement, DyingObserver);
		ObserverManager.AddObserverInstance(FTestFragment_Int::StaticStruct(), EMassObservedOperationFlags::AddElement, SurvivingObserver);
		ObserverManager.AddObserverInstance(FTestFragment_Float::StaticStruct(), EMassObservedOperationFlags::AddElement, DyingObserver);

		FMassElementBitSet IntBitSet;
		IntBitSet.Add(FTestFragment_Int::StaticStruct());
		FMassElementBitSet FloatBitSet;
		FloatBitSet.Add(FTestFragment_Float::StaticStruct());

		AITEST_TRUE("FTestFragment_Int is expected to be observed before the unload"
			, ObserverManager.HasObserversForBitSet(IntBitSet, EMassObservedOperation::AddElement));
		AITEST_TRUE("FTestFragment_Float is expected to be observed before the unload"
			, ObserverManager.HasObserversForBitSet(FloatBitSet, EMassObservedOperation::AddElement));

		// No IsPackageSafeToBroadcastUnloadFor premise here: the fodder module is the sanctioned sacrifice - this
		// test consumes its processor class as the observer, and the assert below bounds the exemption to the
		// sanctioned system types instead.
		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());
		AITEST_TRUE("The unload broadcast is expected to be dispatched", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));

		AITEST_TRUE("FTestFragment_Int is expected to still be observed by the surviving observer"
			, ObserverManager.HasObserversForBitSet(IntBitSet, EMassObservedOperation::AddElement));
		AITEST_FALSE("FTestFragment_Float is expected to no longer be observed once its only observer's module unloads"
			, ObserverManager.HasObserversForBitSet(FloatBitSet, EMassObservedOperation::AddElement));

#if WITH_MASSENTITY_DEBUG
		TArray<const UMassProcessor*> RemainingProcessors;
		ObserverManager.DebugGatherUniqueProcessors(RemainingProcessors);
		AITEST_FALSE("The dying-class observer instance is expected to be pruned from all pipelines"
			, RemainingProcessors.Contains(DyingObserver));
		AITEST_TRUE("The surviving observer instance is expected to remain in its pipeline"
			, RemainingProcessors.Contains(SurvivingObserver));
#endif // WITH_MASSENTITY_DEBUG

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLedger_ObserverSweep_DeadObserverClass, "System.Mass.ModuleElementLedger.ObserverSweep.DeadObserverClass");

/**
 * Rig for the phase manager's own manifest participant: a manager whose registration records (declared-phase
 * explicit seeds, dynamic-registration keys) name a dying-class processor. Observability is the coordinator's
 * reference report - what Initialize re-roots is exactly what the report lists.
 */
struct FPhaseManagerSweepTestBase : FLedgerUnloadingModuleTestBase
{
	UClass* DyingClass = nullptr;
	UObject* Owner = nullptr;
	TUniquePtr<UE::Mass::Testing::FMassTestProcessingPhaseManager> PhaseManager;
	TArray<FMassProcessingPhaseConfig> PhaseConfigs;

	bool SetUpPhaseManagerRig()
	{
		if (SetUpUnloadingModule() == false)
		{
			return false;
		}
		DyingClass = FindObject<UClass>(ModulePackage, TEXT("MassUnloadingTestDynamicProcessor"));
		AITEST_NOT_NULL("The module's dynamic processor class is expected to be reachable", DyingClass);

		Owner = NewObject<UMassTestWorldSubsystem>(GetTransientPackage());
		AddAutoDestroyObject(*Owner);
		PhaseManager = MakeUnique<UE::Mass::Testing::FMassTestProcessingPhaseManager>();
		PhaseConfigs.AddDefaulted(static_cast<int32>(EMassProcessingPhase::MAX));
		PhaseManager->Initialize(*Owner, PhaseConfigs);
		PhaseManager->Start(EntityManager.ToSharedRef());
		return true;
	}

	virtual void TearDown() override
	{
		if (PhaseManager)
		{
			PhaseManager->Deinitialize();
			PhaseManager.Reset();
		}
		FLedgerUnloadingModuleTestBase::TearDown();
	}

	bool CoordinatorReferences(const UObject* Object) const
	{
		TArray<UObject*> Referenced;
		FReferenceFinder Finder(Referenced, /*InOuter=*/nullptr, /*bInRequireDirectOuter=*/false);
		// through the FGCObject interface: the coordinator's override is protected, the collector-facing surface is the base's
		static_cast<FGCObject&>(PhaseManager->GetPhaseCoordinator()).AddReferencedObjects(Finder);
		return Referenced.Contains(Object);
	}
};

/**
 * A declared phase seeded with a dying-class CDO and a survivor, unloaded, then re-resolved before any collection:
 * the manager's weak seed still resolves, so without its own sweep Initialize would hand the CDO back to the
 * coordinator and re-root it. The re-resolved phase is expected to stand, with the survivor and without the dead seed.
 */
struct FPhaseManagerSweep_DeclaredSeedNotReRooted : FPhaseManagerSweepTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManagerRig() == false)
		{
			return false;
		}
		UMassProcessor* DyingCDO = Cast<UMassProcessor>(DyingClass->GetDefaultObject());
		AITEST_NOT_NULL("The dying class is expected to have a UMassProcessor CDO", DyingCDO);

		UMassProcessor* SurvivingSeed = NewObject<UMassTestProcessor_A>(GetTransientPackage());
		AddAutoDestroyObject(*SurvivingSeed);
		UE::Mass::FPhaseDescriptor Descriptor;
		Descriptor.Name = TEXT("MassLedgerTestDeclaredSeedPhase");
		Descriptor.SeedProcessors.Add(DyingCDO);
		Descriptor.SeedProcessors.Add(SurvivingSeed);
		const UE::Mass::FPhaseHandle DeclaredPhase = PhaseManager->RegisterDeclaredPhase(Descriptor);
		AITEST_TRUE("Registering the declared phase is expected to succeed", DeclaredPhase.IsValid());
		AITEST_TRUE("The dying explicit seed is expected to be rooted by the coordinator before the unload", CoordinatorReferences(DyingCDO));
		AITEST_TRUE("The surviving explicit seed is expected to be rooted by the coordinator before the unload", CoordinatorReferences(SurvivingSeed));

		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());
		AITEST_TRUE("The unload broadcast is expected to be dispatched", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));
		AITEST_FALSE("The coordinator's own sweep is expected to have dropped the dying seed", CoordinatorReferences(DyingCDO));

		PhaseManager->Initialize(*Owner, PhaseConfigs);
		AITEST_TRUE("The declared phase is expected to survive re-resolution"
			, PhaseManager->GetPhaseCoordinator().FindPhaseByName(Descriptor.Name) == DeclaredPhase);
		AITEST_TRUE("Re-resolution is expected to hand the surviving seed back to the coordinator", CoordinatorReferences(SurvivingSeed));
		AITEST_FALSE("Re-resolution is expected not to hand the dying seed back to the coordinator", CoordinatorReferences(DyingCDO));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FPhaseManagerSweep_DeclaredSeedNotReRooted, "System.Mass.ModuleElementLedger.PhaseManagerSweep.DeclaredSeedNotReRooted");

/**
 * The manager's dynamic-registration record for a dying-class processor is dropped by the unload, so an
 * unregister call arriving after the broadcast is diagnosed as recordless rather than forwarded; a survivor's
 * record is untouched.
 */
struct FPhaseManagerSweep_DynamicRecordDropped : FPhaseManagerSweepTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManagerRig() == false)
		{
			return false;
		}
		UMassProcessor* DyingProcessor = NewObject<UMassProcessor>(GetTransientPackage(), DyingClass);
		AddAutoDestroyObject(*DyingProcessor);
		UMassProcessor* SurvivingProcessor = NewObject<UMassTestProcessor_A>(GetTransientPackage());
		AddAutoDestroyObject(*SurvivingProcessor);
		AITEST_TRUE("Registering the dying-class processor is expected to be accepted", PhaseManager->RegisterDynamicProcessor(*DyingProcessor));
		AITEST_TRUE("Registering the surviving processor is expected to be accepted", PhaseManager->RegisterDynamicProcessor(*SurvivingProcessor));

		AITEST_TRUE("Any USubsystem or FMassSystem wrapper in the fodder package must be a sanctioned sacrificial type"
			, FodderPackageSystemTypesAreSanctioned());
		AITEST_TRUE("The unload broadcast is expected to be dispatched", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));

		// exactly one: the dying processor's record is gone, the survivor's is consumed normally
		GetTestRunner().AddExpectedMessagePlain(TEXT("has no registration with this manager to remove"), EAutomationExpectedMessageFlags::Contains, 1);
		PhaseManager->UnregisterDynamicProcessor(*DyingProcessor);
		PhaseManager->UnregisterDynamicProcessor(*SurvivingProcessor);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FPhaseManagerSweep_DynamicRecordDropped, "System.Mass.ModuleElementLedger.PhaseManagerSweep.DynamicRecordDropped");

} // namespace FMassModuleElementLedgerTest

UE_ENABLE_OPTIMIZATION_SHIP

#undef LOCTEXT_NAMESPACE
