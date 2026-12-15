// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Mass/ModuleElementLedger.h"
#include "Mass/TestableEnsures.h"
#include "MassEntityTemplate.h"
#include "MassEntityTemplateRegistry.h"
#include "MassEntityTestTypes.h"
#include "MassLogging.h"
#include "MassUnloadingTestUtils.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeExit.h"
#include <atomic>
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#define LOCTEXT_NAMESPACE "MassTest"

UE_DISABLE_OPTIMIZATION_SHIP

namespace FMassTemplateRegistryUnloadTest
{

namespace UnloadingModule = UE::Mass::Test::UnloadingModule;

/** Flags any GLog line containing the needle; the automation framework's expected-message capture misses Log-level lines. */
struct FScopedLogLineCatcher final : public FOutputDevice
{
	explicit FScopedLogLineCatcher(const TCHAR* InNeedle)
		: Needle(InNeedle)
	{
		GLog->AddOutputDevice(this);
	}

	virtual ~FScopedLogLineCatcher() override
	{
		GLog->RemoveOutputDevice(this);
	}

	virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type, const FName&) override
	{
		if (FCString::Strstr(Message, Needle))
		{
			bSeen.store(true, std::memory_order_relaxed);
		}
	}

	bool WasSeen()
	{
		// logging can be threaded, so drain it before reading the flag
		GLog->FlushThreadedLogs();
		return bSeen.load(std::memory_order_relaxed);
	}

	const TCHAR* Needle;
	std::atomic<bool> bSeen = false;
};

/**
 * The template registry's manifest unload participant, against element types the fodder module hosts: unloading the
 * package drops every hosted template whose composition carries a fodder type, while a template composed purely of
 * surviving types stays registered.
 * A template copy held outside the registry survives the drop while the registry lookup misses - the registry only
 * sheds its own references.
 * The fodder module is not a link dependency, so its types are reached by name.
 */
struct FTemplateRegistry_UnloadDropsDyingTemplates : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;

		FMassEntityTemplateRegistry TemplateRegistry;
		TemplateRegistry.Initialize(EntityManager);

		AITEST_NOT_NULL("The sacrificial module is expected to load", UnloadingModule::LoadTestTypesModule());

		UPackage* FodderPackage = FindPackage(nullptr, UnloadingModule::ScriptPackagePath);
		AITEST_NOT_NULL("The sacrificial module's script package is expected to resolve", FodderPackage);
		const UScriptStruct* FodderFragment = FindObject<UScriptStruct>(FodderPackage, TEXT("MassUnloadingTestFragment_Int"));
		AITEST_NOT_NULL("The sacrificial fragment type is expected to exist", FodderFragment);

		AITEST_TRUE("The sacrificial package is expected to be Mass-relevant"
			, UnloadingModule::RestoreFodderPackageLedgerRecord(FodderPackage->GetFName()));

		// the record restore also covers this test's own failure paths, so later fodder tests start from a seen package
		ON_SCOPE_EXIT
		{
			UnloadingModule::BroadcastRegisteredFor(UnloadingModule::ModuleName);
		};

		FMassEntityTemplateData DyingTemplateData;
		DyingTemplateData.SetTemplateName(TEXT("UnloadFodderTemplate"));
		DyingTemplateData.AddFragment(TNotNull<const UScriptStruct*>(FodderFragment));
		DyingTemplateData.AddFragment<FTestFragment_Int>();

		FMassEntityTemplateData SurvivorTemplateData;
		SurvivorTemplateData.SetTemplateName(TEXT("UnloadSurvivorTemplate"));
		SurvivorTemplateData.AddFragment<FTestFragment_Int>();

		const FMassEntityTemplateID DyingTemplateID = FMassEntityTemplateIDFactory::Make(FGuid::NewGuid());
		const FMassEntityTemplateID SurvivorTemplateID = FMassEntityTemplateIDFactory::Make(FGuid::NewGuid());
		const TSharedRef<FMassEntityTemplate> DyingTemplateCopy = TemplateRegistry.FindOrAddTemplate(DyingTemplateID, MoveTemp(DyingTemplateData));
		TemplateRegistry.FindOrAddTemplate(SurvivorTemplateID, MoveTemp(SurvivorTemplateData));
		AITEST_NOT_NULL("The fodder-composed template is expected to be registered", TemplateRegistry.FindTemplateFromTemplateID(DyingTemplateID));
		AITEST_NOT_NULL("The survivor template is expected to be registered", TemplateRegistry.FindTemplateFromTemplateID(SurvivorTemplateID));

		AITEST_TRUE("The unload broadcast is expected to run", UnloadingModule::BroadcastUnloadFor(FodderPackage->GetFName()));

		AITEST_NULL("The fodder-composed template is expected to be dropped by the unload"
			, TemplateRegistry.FindTemplateFromTemplateID(DyingTemplateID));
		AITEST_NOT_NULL("The survivor template is expected to remain registered", TemplateRegistry.FindTemplateFromTemplateID(SurvivorTemplateID));

		// the registry only sheds its own references: an outside copy stays alive and usable
		AITEST_TRUE("A template copy held outside the registry is expected to survive the drop", DyingTemplateCopy->IsValid());
		AITEST_EQUAL("The surviving copy is expected to keep its template ID", DyingTemplateCopy->GetTemplateID(), DyingTemplateID);

		// A second unload event must still drop fodder-composed templates: the first event quarantined the type's
		// index, and a template registered afterwards carries that same index, since a same-type registration hands
		// the quarantined index back.
		// This leg is the only coverage of the dying-index walk visiting quarantined entries.
		const UScriptStruct* FodderSparseFragment = FindObject<UScriptStruct>(FodderPackage, TEXT("MassUnloadingTestSparseFragment"));
		AITEST_NOT_NULL("The sacrificial sparse fragment type is expected to exist", FodderSparseFragment);
		FMassEntityTemplateData SecondDyingData;
		SecondDyingData.SetTemplateName(TEXT("UnloadFodderTemplate2"));
		SecondDyingData.AddFragment(TNotNull<const UScriptStruct*>(FodderFragment));
		FMassEntityTemplateData SparseDyingData;
		SparseDyingData.SetTemplateName(TEXT("UnloadFodderSparseTemplate"));
		SparseDyingData.AddFragment(TNotNull<const UScriptStruct*>(FodderSparseFragment));
		const FMassEntityTemplateID SecondDyingID = FMassEntityTemplateIDFactory::Make(FGuid::NewGuid());
		const FMassEntityTemplateID SparseDyingID = FMassEntityTemplateIDFactory::Make(FGuid::NewGuid());
		TemplateRegistry.FindOrAddTemplate(SecondDyingID, MoveTemp(SecondDyingData));
		TemplateRegistry.FindOrAddTemplate(SparseDyingID, MoveTemp(SparseDyingData));

		AITEST_TRUE("The record restore between unloads is expected to make the package Mass-relevant again"
			, UnloadingModule::RestoreFodderPackageLedgerRecord(FodderPackage->GetFName()));
		AITEST_TRUE("The unload broadcast is expected to be repeatable", UnloadingModule::BroadcastUnloadFor(FodderPackage->GetFName()));
		AITEST_NULL("A fodder-composed template registered after the first unload is expected to be dropped by the second"
			, TemplateRegistry.FindTemplateFromTemplateID(SecondDyingID));
		AITEST_NULL("A template composed purely of a dying sparse fragment is expected to be dropped"
			, TemplateRegistry.FindTemplateFromTemplateID(SparseDyingID));
		AITEST_NOT_NULL("The survivor template is expected to survive a repeat unload"
			, TemplateRegistry.FindTemplateFromTemplateID(SurvivorTemplateID));

		FMassEntityTemplateData PostUnloadTemplateData;
		PostUnloadTemplateData.SetTemplateName(TEXT("PostUnloadTemplate"));
		PostUnloadTemplateData.AddFragment<FTestFragment_Float>();
		const FMassEntityTemplateID PostUnloadTemplateID = FMassEntityTemplateIDFactory::Make(FGuid::NewGuid());
		TemplateRegistry.FindOrAddTemplate(PostUnloadTemplateID, MoveTemp(PostUnloadTemplateData));
		AITEST_NOT_NULL("Registering a template after an unload is expected to work"
			, TemplateRegistry.FindTemplateFromTemplateID(PostUnloadTemplateID));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FTemplateRegistry_UnloadDropsDyingTemplates, "System.Mass.EntityTemplate.UnloadDropsDyingTemplates");

/**
 * The drop against an unload event whose affected sets are incomplete: a package the ledger never observed
 * registering makes bAffectedSetsComplete false, so template matching rests on IsAffected's package-name fallback.
 * The participant reports that state with its own log line, pinned here since the drop outcome is the same as in
 * the complete-sets case.
 */
struct FTemplateRegistry_UnloadWithIncompleteAffectedSetsDropsDyingTemplates : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::Test::FInProgressTestScope TestScope;

		FMassEntityTemplateRegistry TemplateRegistry;
		TemplateRegistry.Initialize(EntityManager);

		AITEST_NOT_NULL("The sacrificial module is expected to load", UnloadingModule::LoadTestTypesModule());

		UPackage* FodderPackage = FindPackage(nullptr, UnloadingModule::ScriptPackagePath);
		AITEST_NOT_NULL("The sacrificial module's script package is expected to resolve", FodderPackage);
		const UScriptStruct* FodderFragment = FindObject<UScriptStruct>(FodderPackage, TEXT("MassUnloadingTestFragment_Int"));
		AITEST_NOT_NULL("The sacrificial fragment type is expected to exist", FodderFragment);

		AITEST_TRUE("The sacrificial package is expected to be Mass-relevant"
			, UnloadingModule::RestoreFodderPackageLedgerRecord(FodderPackage->GetFName()));

		ON_SCOPE_EXIT
		{
			UnloadingModule::BroadcastRegisteredFor(UnloadingModule::ModuleName);
		};

		FMassEntityTemplateData DyingTemplateData;
		DyingTemplateData.SetTemplateName(TEXT("IncompleteSetsFodderTemplate"));
		DyingTemplateData.AddFragment(TNotNull<const UScriptStruct*>(FodderFragment));
		const FMassEntityTemplateID DyingTemplateID = FMassEntityTemplateIDFactory::Make(FGuid::NewGuid());
		TemplateRegistry.FindOrAddTemplate(DyingTemplateID, MoveTemp(DyingTemplateData));

		// the ledger backfills SeenPackages with every loaded script package at initialization, so only a package
		// created after that and never broadcast as registered classifies as unseen and makes the affected sets
		// incomplete
		// the participant reports that state with a dedicated log line
		static int32 UniqueSuffix = 0;
		const FString UnseenPackagePath = FString::Printf(TEXT("/Script/MassTemplateRegistryUnloadTestBogus_%d"), UniqueSuffix++);
		const FName UnseenPackageName(*UnseenPackagePath);
		UPackage* UnseenPackage = CreatePackage(*UnseenPackagePath);
		AITEST_NOT_NULL("The unseen package is expected to resolve", UnseenPackage);
		ON_SCOPE_EXIT
		{
			const FString RetiredName = FString::Printf(TEXT("/MassTemplateRegistryRetired%s"), *UnseenPackagePath.Replace(TEXT("/"), TEXT("_")));
			UnseenPackage->Rename(*RetiredName, nullptr, REN_NonTransactional | REN_DontCreateRedirectors);
			UnseenPackage->MarkAsGarbage();
		};
		GetTestRunner().AddExpectedMessagePlain(TEXT("packages the ledger never observed registering")
			, EAutomationExpectedMessageFlags::Contains, -1);
		FScopedLogLineCatcher IncompleteSetsCatcher(TEXT("affected sets incomplete; matching entity templates against the tracker's types"));
		{
			// LogMass defaults to Warning, and the report is pinned by its Log-level line
			LOG_SCOPE_VERBOSITY_OVERRIDE(LogMass, ELogVerbosity::Log);
			AITEST_TRUE("The two-package unload broadcast is expected to run"
				, UnloadingModule::BroadcastUnloadFor({ FodderPackage->GetFName(), UnseenPackageName }));
		}
		AITEST_TRUE("The participant is expected to have reported the incomplete affected sets", IncompleteSetsCatcher.WasSeen());

		AITEST_NULL("The fodder-composed template is expected to be dropped despite the incomplete affected sets"
			, TemplateRegistry.FindTemplateFromTemplateID(DyingTemplateID));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FTemplateRegistry_UnloadWithIncompleteAffectedSetsDropsDyingTemplates
	, "System.Mass.EntityTemplate.UnloadWithIncompleteAffectedSetsDropsDyingTemplates");

} // namespace FMassTemplateRegistryUnloadTest

UE_ENABLE_OPTIMIZATION_SHIP

#undef LOCTEXT_NAMESPACE
