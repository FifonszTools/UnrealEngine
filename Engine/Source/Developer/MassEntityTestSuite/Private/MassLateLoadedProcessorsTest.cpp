// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "HAL/IConsoleManager.h"
#include "Mass/EntityManager.h"
#include "Mass/ModuleElementLedger.h"
#include "Mass/PhaseCoordinator.h"
#include "Mass/Processor.h"
#include "Mass/TestableEnsures.h"
#include "MassEntitySettings.h"
#include "MassEntitySettingsInternal.h"
#include "MassEntityTestTypes.h"
#include "MassProcessingPhaseManager.h"
#include "MassLateLoadTestUtils.h"
#include "MassUnloadingTestUtils.h"
#include "Misc/CoreDelegates.h"
#include "Misc/ScopeExit.h"
#include "ModuleElementLedgerImpl.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace FMassLateLoadedProcessorsTest
{

namespace UnloadingModule = UE::Mass::Test::UnloadingModule;
using UE::Mass::Settings::Private::FProcessorsAddedAccess;
using UE::Mass::Test::LateLoad::FLateLoadTestBase;

/**
 * The load signal on a detached ledger: a terminal registration records a notification and binds the begin frame only while load participants exist,
 * a registration under no module name counts too, the notification reaches every participant once, and the handler unbinds itself.
 */
struct FLateLoad_LedgerBindsBeginFrameOnlyWhilePending : FAITestBase
{
	virtual bool InstantTest() override
	{
		// declared ahead of the ledger: its destructor unbinds the begin frame before the callback's capture goes
		int32 NotificationCount = 0;
		UE::Mass::FModuleElementLedger Ledger(UE::Mass::FModuleElementLedger::EMode::Detached);
		const FName FirstModule = UnloadingModule::ModuleName;
		const FName SecondModule = TEXT("MassEntityTestSuite");

		AITEST_FALSE("A fresh ledger is expected not to be bound to the begin frame", FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));

		Ledger.OnCompiledInUObjectsRegistered(FirstModule, ECompiledInUObjectsRegisteredStatus::PostCDO);
		AITEST_FALSE("A registration with no load participant is expected to record nothing", Ledger.IsLoadNotificationPending());
		AITEST_FALSE("A registration with no load participant is expected to leave the begin frame unbound"
			, FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));

		UE::Mass::FModuleLoadParticipantHandle Handle = Ledger.RegisterLoadParticipant([&NotificationCount]()
			{
				++NotificationCount;
			}, TEXT("LateLoadTest"));
		AITEST_TRUE("The load participant is expected to register", Handle.IsValid());

		Ledger.OnCompiledInUObjectsRegistered(FirstModule, ECompiledInUObjectsRegisteredStatus::PreCDO);
		AITEST_FALSE("A non-terminal registration status is expected to record nothing", Ledger.IsLoadNotificationPending());

		Ledger.OnCompiledInUObjectsRegistered(FirstModule, ECompiledInUObjectsRegisteredStatus::PostCDO);
		Ledger.OnCompiledInUObjectsRegistered(SecondModule, ECompiledInUObjectsRegisteredStatus::SkippedCDO);
		Ledger.OnCompiledInUObjectsRegistered(FirstModule, ECompiledInUObjectsRegisteredStatus::PostCDO);
		AITEST_TRUE("Terminal registrations are expected to leave a notification pending", Ledger.IsLoadNotificationPending());
		AITEST_TRUE("A pending notification is expected to bind the begin frame", FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));
		AITEST_EQUAL("Nothing is expected to be delivered before the begin frame", NotificationCount, 0);

		Ledger.NotifyLoadParticipants();
		AITEST_EQUAL("The participant is expected to be notified exactly once for all pending registrations", NotificationCount, 1);
		AITEST_FALSE("The handler is expected to unbind itself", FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));
		AITEST_FALSE("The notification is expected to be consumed", Ledger.IsLoadNotificationPending());

		Ledger.NotifyLoadParticipants();
		AITEST_EQUAL("A notification with nothing pending is expected to reach nobody", NotificationCount, 1);

		// RegisterDelayedCompiledInTypes ends in a terminal broadcast carrying no module name
		Ledger.OnCompiledInUObjectsRegistered(NAME_None, ECompiledInUObjectsRegisteredStatus::PostCDO);
		AITEST_TRUE("A registration under no module name is expected to leave a notification pending", Ledger.IsLoadNotificationPending());
		Ledger.NotifyLoadParticipants();
		AITEST_EQUAL("A registration under no module name is expected to notify the participant", NotificationCount, 2);

		Ledger.UnregisterLoadParticipant(Handle);
		AITEST_FALSE("Unregistering is expected to reset the handle", Handle.IsValid());
		Ledger.OnCompiledInUObjectsRegistered(FirstModule, ECompiledInUObjectsRegisteredStatus::PostCDO);
		AITEST_FALSE("With the last participant gone a registration is expected to record nothing", Ledger.IsLoadNotificationPending());
		AITEST_FALSE("With the last participant gone the begin frame is expected to stay unbound"
			, FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_LedgerBindsBeginFrameOnlyWhilePending, "System.Mass.LateLoadedProcessors.Ledger.BindsBeginFrameOnlyWhilePending");

#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
using UE::Mass::Test::LateLoad::FCountingLoadParticipant;

/**
 * A ledger retired with a load notification pending drops it, unbinds the begin frame and forgets its load participants.
 * The revived ledger reports the earlier registration stale,
 * and delivers only what is recorded after the revival, to the participants registered since.
 * The ledger is a swap-created live instance, retired and revived in place.
 */
struct FLateLoad_LedgerRetireDropsPendingNotification : FAITestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::FScopedLedgerSwap LedgerSwap;
		UE::Mass::FModuleElementLedger& Ledger = UE::Mass::FModuleElementLedger::Get();
		FCountingLoadParticipant Participant(Ledger);
		AITEST_TRUE("The premise: the load participant registers", Participant.Handle.IsValid());

		// no module name, so no package record is built
		Ledger.OnCompiledInUObjectsRegistered(NAME_None, ECompiledInUObjectsRegisteredStatus::PostCDO);
		AITEST_TRUE("The premise: the registration leaves a notification pending", Ledger.IsLoadNotificationPending());
		AITEST_TRUE("The premise: the begin frame is bound", FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));

		UE::Mass::FModuleElementLedger::RetireInstance();
		AITEST_FALSE("The retirement is expected to drop the pending notification", Ledger.IsLoadNotificationPending());
		AITEST_FALSE("The retirement is expected to unbind the begin frame", FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));

		AITEST_TRUE("The premise: the revival reuses the retired instance", &UE::Mass::FModuleElementLedger::Get() == &Ledger);
		AITEST_FALSE("The revived ledger is expected to report the earlier registration stale"
			, Ledger.IsLoadParticipantRegistrationCurrent(Participant.Handle));
		FCountingLoadParticipant RevivedParticipant(Ledger);
		AITEST_TRUE("The premise: a load participant registers with the revived ledger", RevivedParticipant.Handle.IsValid());
		Ledger.NotifyLoadParticipants();
		AITEST_EQUAL("The notification recorded before the retirement is expected not to be delivered after the revival"
			, RevivedParticipant.NotificationCount, 0);

		Ledger.OnCompiledInUObjectsRegistered(NAME_None, ECompiledInUObjectsRegisteredStatus::PostCDO);
		AITEST_TRUE("A registration after the revival is expected to leave a notification pending", Ledger.IsLoadNotificationPending());
		Ledger.NotifyLoadParticipants();
		AITEST_EQUAL("The revived ledger is expected to deliver to the participant registered since, once", RevivedParticipant.NotificationCount, 1);
		AITEST_EQUAL("The retired registration is expected to receive nothing", Participant.NotificationCount, 0);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_LedgerRetireDropsPendingNotification
	, "System.Mass.LateLoadedProcessors.Ledger.RetireDropsPendingNotification");
#endif // UE_WITH_MASS_TYPE_LEDGER_DEBUG

/**
 * A processor class registering after the list was built joins the list and its phase bucket and is broadcast once.
 * A registration bringing nothing new broadcasts nothing.
 */
struct FLateLoad_SettingsBroadcastsAddedProcessorOnce : FLateLoadTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpLateLoad() == false)
		{
			return false;
		}
		const uint32 SerialBefore = FProcessorsAddedAccess::GetProcessorsAddedSerial(*Settings);
		const EMassProcessingPhase Phase = AutoCDO->GetResolvedProcessingPhase();
		AITEST_TRUE("The premise: the processor declares a well-known phase", Phase < EMassProcessingPhase::MAX);

		if (SimulateLateRegistration() == false)
		{
			return false;
		}

		AITEST_TRUE("The processor is expected to join the list", Settings->ProcessorCDOs.Contains(AutoCDO));
		AITEST_TRUE("The processor is expected to join its phase's bucket"
			, Settings->GetProcessingPhaseConfig(Phase).ProcessorCDOs.Contains(AutoCDO));
		AITEST_EQUAL("Exactly one broadcast is expected", AddedBroadcasts.Num(), 1);
		AITEST_TRUE("The broadcast is expected to carry the processor", AddedBroadcasts[0].Contains(AutoCDO));
		AITEST_EQUAL("The serial is expected to advance by one", FProcessorsAddedAccess::GetProcessorsAddedSerial(*Settings), SerialBefore + 1);

		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("A registration bringing no new processor is expected not to broadcast", AddedBroadcasts.Num(), 1);
		AITEST_EQUAL("A registration bringing no new processor is expected to leave the serial"
			, FProcessorsAddedAccess::GetProcessorsAddedSerial(*Settings), SerialBefore + 1);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_SettingsBroadcastsAddedProcessorOnce, "System.Mass.LateLoadedProcessors.Settings.BroadcastsAddedProcessorOnce");

/**
 * Unload then rebuild before the collection: the swept class still resolves, as it does in the frames between a real unload and the GC destroying it,
 * and a rebuild in that window neither lists it again, nor roots its CDO, nor broadcasts it.
 */
struct FLateLoad_SettingsSkipsUnloadedClassUntilCollected : FLateLoadTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpLateLoad() == false || SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_TRUE("The premise: the processor is listed before the unload", Settings->ProcessorCDOs.Contains(AutoCDO));
		const bool bSettingsRootCDO = DoSettingsRootAutoCDO();
		AITEST_EQUAL("The premise: the settings track a root on the listed CDO exactly when they root it"
			, FMassEntitySettingsTestAccess::IsListedRoot(*Settings, *AutoCDO), bSettingsRootCDO);
		AITEST_EQUAL("The premise: the listed CDO is rooted exactly when the settings or another owner root it"
			, AutoCDO->IsRooted(), bSettingsRootCDO || bAutoCDORootedByOthers);
		if (bSettingsRootCDO == false)
		{
			GetTestRunner().AddInfo(TEXT("The settings do not root the processor's CDO in this run, so the root release is not exercised"));
		}
		AITEST_TRUE("The premise: the module's package is Mass-relevant"
			, UnloadingModule::RestoreFodderPackageLedgerRecord(ModulePackage->GetFName()));

		AITEST_TRUE("The unload broadcast is expected to run", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));
		AITEST_FALSE("The unload is expected to drop the processor", Settings->ProcessorCDOs.Contains(AutoCDO));
		AITEST_EQUAL("The unload is expected to leave the processor's CDO only the root the settings did not take"
			, AutoCDO->IsRooted(), bAutoCDORootedByOthers);
		AITEST_TRUE("The unload is expected to record the class as dead", FMassEntitySettingsTestAccess::IsDead(*Settings, AutoClass));
		const int32 BroadcastsBefore = AddedBroadcasts.Num();

		// the registration broadcast also restores the package's ledger record for later tests
		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_FALSE("A rebuild before the collection is expected not to list the unloaded class", Settings->ProcessorCDOs.Contains(AutoCDO));
		AITEST_EQUAL("A rebuild before the collection is expected not to root the unloaded class's CDO", AutoCDO->IsRooted(), bAutoCDORootedByOthers);
		AITEST_EQUAL("A rebuild before the collection is expected not to broadcast", AddedBroadcasts.Num(), BroadcastsBefore);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_SettingsSkipsUnloadedClassUntilCollected
	, "System.Mass.LateLoadedProcessors.Settings.SkipsUnloadedClassUntilCollected");

/**
 * A rebuild dropping a listed class releases the root the settings took on its CDO, and keeps one already set when the class was listed;
 * an unload keeps that root too. The settings' own roots are seeded with AddListedRoot, so the rebuild's release runs in every config.
 */
struct FLateLoad_SettingsDropKeepsForeignRoot : FLateLoadTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpLateLoad() == false || SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_TRUE("The premise: the processor is listed", Settings->ProcessorCDOs.Contains(AutoCDO));

		ON_SCOPE_EXIT
		{
			RestoreRoot(AutoCDO, bAutoCDORootedByOthers);
		};
		FMassEntitySettingsTestAccess::AddListedRoot(*Settings, *AutoCDO);
		AutoClass->ClassFlags |= CLASS_NewerVersionExists;
		FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
		AutoClass->ClassFlags &= ~CLASS_NewerVersionExists;
		AITEST_FALSE("The premise: the rebuild drops the replaced class", Settings->ProcessorCDOs.Contains(AutoCDO));
		AITEST_FALSE("The rebuild is expected to release the root the settings took", AutoCDO->IsRooted());

		// rooted while unlisted, so the root is already set when the rebuild lists the class again
		AutoCDO->AddToRoot();
		FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
		AITEST_TRUE("The premise: the rebuild lists the restored class again", Settings->ProcessorCDOs.Contains(AutoCDO));
		// another listed CDO whose root the settings track, seeded when they track none, which makes the rebuild run its release
		UMassProcessor* SurvivorCDO = FindOtherListedCDO();
		AITEST_NOT_NULL("The premise: another CDO is listed", SurvivorCDO);
		const bool bSeedSurvivorRoot = FMassEntitySettingsTestAccess::IsListedRoot(*Settings, *SurvivorCDO) == false;
		const bool bSurvivorWasRooted = SurvivorCDO->IsRooted();
		if (bSeedSurvivorRoot)
		{
			FMassEntitySettingsTestAccess::AddListedRoot(*Settings, *SurvivorCDO);
		}
		ON_SCOPE_EXIT
		{
			if (bSeedSurvivorRoot)
			{
				RestoreRoot(SurvivorCDO, bSurvivorWasRooted);
			}
		};
		AITEST_FALSE("The premise: the settings do not track the root already set on the relisted CDO"
			, FMassEntitySettingsTestAccess::IsListedRoot(*Settings, *AutoCDO));

		AutoClass->ClassFlags |= CLASS_NewerVersionExists;
		FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
		AutoClass->ClassFlags &= ~CLASS_NewerVersionExists;
		AITEST_FALSE("The premise: the rebuild drops the replaced class again", Settings->ProcessorCDOs.Contains(AutoCDO));
		AITEST_TRUE("The rebuild is expected to leave a root the settings did not add", AutoCDO->IsRooted());
		AITEST_TRUE("The rebuild is expected to keep the root the settings took on a CDO still listed"
			, SurvivorCDO->IsRooted() && Settings->ProcessorCDOs.Contains(SurvivorCDO));

		FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
		AITEST_TRUE("The premise: the module's package is Mass-relevant"
			, UnloadingModule::RestoreFodderPackageLedgerRecord(ModulePackage->GetFName()));
		// the base restores the settings' view of the class; this restores the ledger record every sweep drops for the swept package
		ON_SCOPE_EXIT
		{
			UnloadingModule::BroadcastRegisteredFor(UnloadingModule::ModuleName);
			Ledger->NotifyLoadParticipants();
		};
		AITEST_TRUE("The unload broadcast is expected to run", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));
		AITEST_FALSE("The premise: the unload drops the processor", Settings->ProcessorCDOs.Contains(AutoCDO));
		AITEST_TRUE("The unload is expected to leave a root the settings did not add", AutoCDO->IsRooted());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_SettingsDropKeepsForeignRoot, "System.Mass.LateLoadedProcessors.Settings.DropKeepsForeignRoot");

/**
 * A rebuild drops a listed class that reinstancing replaced (CLASS_NewerVersionExists), that reload renamed into the transient package
 * ahead of that flag, or that is deprecated (CLASS_Deprecated), and gives back the root it took for the class's CDO.
 * Only the deprecated case warns, and only once across repeated rebuilds; a deprecated class that does not auto-register is skipped silently.
 * Another listed CDO keeps its root state and stays listed.
 */
struct FLateLoad_SettingsDropsReplacedOrDeprecatedClass : FLateLoadTestBase
{
	enum class EDropCase : uint8
	{
		NewerVersionExists,
		TransientPackage,
		Deprecated,
	};

	static const TCHAR* GetCaseName(const EDropCase Case)
	{
		switch (Case)
		{
		case EDropCase::NewerVersionExists:
			return TEXT("CLASS_NewerVersionExists");
		case EDropCase::TransientPackage:
			return TEXT("renamed into the transient package");
		default:
			return TEXT("CLASS_Deprecated");
		}
	}

	virtual bool InstantTest() override
	{
		if (SetUpLateLoad() == false || SimulateLateRegistration() == false)
		{
			return false;
		}
		const bool bSettingsRootCDO = DoSettingsRootAutoCDO();
		if (bSettingsRootCDO == false)
		{
			GetTestRunner().AddInfo(TEXT("The settings do not root the processor's CDO in this run, so the root release is not exercised"));
		}
		const FName OriginalName = AutoClass->GetFName();
		FMassEntitySettingsTestAccess::ForgetDeprecationWarning(*Settings, AutoClass);
#if !NO_LOGGING
		// exactly one across the whole test: the deprecated case rebuilds twice, and the other cases stay silent
		GetTestRunner().AddExpectedMessagePlain(
			FString::Printf(TEXT("%s is deprecated and no longer joins the processor list"), *OriginalName.ToString())
			, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
#endif // !NO_LOGGING
		constexpr ERenameFlags RenameFlags = REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty;

		for (const EDropCase Case : { EDropCase::NewerVersionExists, EDropCase::TransientPackage, EDropCase::Deprecated })
		{
			const TCHAR* CaseName = GetCaseName(Case);
			AITEST_TRUE(*FString::Printf(TEXT("The premise (%s): the processor is listed"), CaseName), Settings->ProcessorCDOs.Contains(AutoCDO));
			AITEST_EQUAL(*FString::Printf(TEXT("The premise (%s): the settings track a root on the listed CDO exactly when they root it"), CaseName)
				, FMassEntitySettingsTestAccess::IsListedRoot(*Settings, *AutoCDO), bSettingsRootCDO);
			AITEST_EQUAL(*FString::Printf(TEXT("The premise (%s): the listed CDO is rooted exactly when the settings or others root it"), CaseName)
				, AutoCDO->IsRooted(), bSettingsRootCDO || bAutoCDORootedByOthers);
			// a CDO whose root the settings track shows the release spares the roots they keep, so it is preferred over any other listed CDO
			UMassProcessor* SurvivorCDO = FindOtherListedCDO();
			AITEST_NOT_NULL(*FString::Printf(TEXT("The premise (%s): another CDO is listed"), CaseName), SurvivorCDO);
			const bool bSurvivorWasRooted = SurvivorCDO->IsRooted();
			// the settings root the processor's CDO only in a cooked build that creates the CDO after the initial load,
			// where the editor-only settings-page filter is compiled out and the module's other processors are listed and rooted too
			AITEST_TRUE(*FString::Printf(TEXT("The premise (%s): the settings track another CDO's root when they root the processor's"), CaseName)
				, bSettingsRootCDO == false || FMassEntitySettingsTestAccess::IsListedRoot(*Settings, *SurvivorCDO));

			if (Case == EDropCase::TransientPackage)
			{
				AutoClass->Rename(*FString::Printf(TEXT("LATELOADTEST_%s"), *OriginalName.ToString()), GetTransientPackage(), RenameFlags);
			}
			else
			{
				AutoClass->ClassFlags |= (Case == EDropCase::Deprecated ? CLASS_Deprecated : CLASS_NewerVersionExists);
			}
			ON_SCOPE_EXIT
			{
				if (Case == EDropCase::TransientPackage)
				{
					AutoClass->Rename(*OriginalName.ToString(), ModulePackage, RenameFlags);
				}
				else
				{
					AutoClass->ClassFlags &= ~(Case == EDropCase::Deprecated ? CLASS_Deprecated : CLASS_NewerVersionExists);
				}
				// lists the class again under its restored state for the next case
				FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
			};
			FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
			if (Case == EDropCase::Deprecated)
			{
				FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
			}

			AITEST_FALSE(*FString::Printf(TEXT("A rebuild is expected to drop a class %s"), CaseName), Settings->ProcessorCDOs.Contains(AutoCDO));
			AITEST_FALSE(*FString::Printf(TEXT("A rebuild dropping a class %s is expected to stop tracking its CDO's root"), CaseName)
				, FMassEntitySettingsTestAccess::IsListedRoot(*Settings, *AutoCDO));
			AITEST_EQUAL(*FString::Printf(TEXT("A rebuild dropping a class %s is expected to release only the root the settings took"), CaseName)
				, AutoCDO->IsRooted(), bAutoCDORootedByOthers);
			AITEST_EQUAL(*FString::Printf(TEXT("A rebuild dropping a class %s is expected to leave the other CDOs' roots as they were"), CaseName)
				, SurvivorCDO->IsRooted(), bSurvivorWasRooted);
			AITEST_TRUE(*FString::Printf(TEXT("A rebuild dropping a class %s is expected to keep the other CDOs listed"), CaseName)
				, Settings->ProcessorCDOs.Contains(SurvivorCDO));
		}

#if !NO_LOGGING
		AITEST_TRUE("The auto-registering deprecated class is expected to be recorded as warned about"
			, FMassEntitySettingsTestAccess::HasWarnedAboutDeprecation(*Settings, AutoClass));
#endif // !NO_LOGGING

		// a deprecated class that does not auto-register: with the warned path forgotten, a warning here would be the second the test sees
		FMassEntitySettingsTestAccess::ForgetDeprecationWarning(*Settings, AutoClass);
		ON_SCOPE_EXIT
		{
			AutoClass->ClassFlags &= ~CLASS_Deprecated;
			FMassEntitySettingsTestAccess::SetAutoRegisterWithoutPersisting(*AutoCDO, true);
			// the class's constructor value
			FMassEntitySettingsTestAccess::SetCanShowUpInSettings(*AutoCDO, false);
			FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
		};
		AITEST_TRUE("The auto-registration flag is expected to be writable"
			, FMassEntitySettingsTestAccess::SetAutoRegisterWithoutPersisting(*AutoCDO, false));
		// lifts the settings-page filter so the premise rebuild lists the class while it is not deprecated,
		// leaving the deprecation filter as the only one that can drop it afterwards
		[[maybe_unused]] const bool bCanShowUpWritable = FMassEntitySettingsTestAccess::SetCanShowUpInSettings(*AutoCDO, true);
#if WITH_EDITOR
		AITEST_TRUE("The settings-page visibility flag is expected to be writable where WITH_EDITOR is set", bCanShowUpWritable);
#endif // WITH_EDITOR
		FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
		AITEST_TRUE("The premise: a class that does not auto-register is listed while not deprecated", Settings->ProcessorCDOs.Contains(AutoCDO));
		AutoClass->ClassFlags |= CLASS_Deprecated;
		FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
		FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
		AITEST_FALSE("A rebuild is expected to drop a deprecated class that does not auto-register", Settings->ProcessorCDOs.Contains(AutoCDO));
#if !NO_LOGGING
		AITEST_FALSE("A deprecated class that does not auto-register is expected not to be warned about"
			, FMassEntitySettingsTestAccess::HasWarnedAboutDeprecation(*Settings, AutoClass));
#endif // !NO_LOGGING
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_SettingsDropsReplacedOrDeprecatedClass
	, "System.Mass.LateLoadedProcessors.Settings.DropsReplacedOrDeprecatedClass");

/** A class an unload swept is reported again once its module is remounted, its old class collected and a new one registered under the same path. */
struct FLateLoad_SettingsReportsRemountedClassAgain : FLateLoadTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpLateLoad() == false || SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the first registration reports the processor", CountBroadcastsContaining(AutoCDO), 1);
		AITEST_TRUE("The premise: the module's package is Mass-relevant"
			, UnloadingModule::RestoreFodderPackageLedgerRecord(ModulePackage->GetFName()));
		AITEST_TRUE("The unload broadcast is expected to run", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));
		AITEST_FALSE("The unload is expected to forget that the class was announced"
			, FMassEntitySettingsTestAccess::IsAnnounced(*Settings, AutoClass));

		FMassEntitySettingsTestAccess::ForgetDeath(*Settings, AutoClass);
		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_TRUE("The remounted class is expected to be listed again", Settings->ProcessorCDOs.Contains(AutoCDO));
		AITEST_EQUAL("The remounted class is expected to be reported again", CountBroadcastsContaining(AutoCDO), 2);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_SettingsReportsRemountedClassAgain, "System.Mass.LateLoadedProcessors.Settings.ReportsRemountedClassAgain");

#if WITH_EDITOR
/** A class activated through AddToActiveProcessorsList is never reported by a later load notification, so running worlds do not receive it. */
struct FLateLoad_SettingsDoesNotReportExplicitlyActivatedClass : FLateLoadTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpLateLoad() == false)
		{
			return false;
		}
		UClass* DynamicClass = FindObject<UClass>(ModulePackage, TEXT("MassUnloadingTestDynamicProcessor"));
		AITEST_NOT_NULL("The module's dynamic processor class is expected to exist", DynamicClass);
		UMassProcessor* DynamicCDO = Cast<UMassProcessor>(DynamicClass->GetDefaultObject());
		AITEST_NOT_NULL("The dynamic processor's CDO is expected to exist", DynamicCDO);
		AITEST_FALSE("The premise: the dynamic processor does not auto-register", DynamicCDO->ShouldAutoAddToGlobalList());
		AITEST_FALSE("The premise: the dynamic processor is not listed", Settings->ProcessorCDOs.Contains(DynamicCDO));
		const bool bWasAnnounced = FMassEntitySettingsTestAccess::IsAnnounced(*Settings, DynamicClass);

		// the activation flips the CDO to auto-register; the rebuild then drops it again and releases any root it took
		// the persisting setter on purpose: where WITH_EDITOR is set, AddToActiveProcessorsList already wrote true to DefaultMass.ini,
		// and this overwrites the entry with an explicit false (UMassProcessor is ConfigDoNotCheckDefaults),
		// so the next launch does not auto-register the class
		ON_SCOPE_EXIT
		{
			DynamicCDO->SetShouldAutoRegisterWithGlobalList(false);
			FMassEntitySettingsTestAccess::SetAnnounced(*Settings, DynamicClass, bWasAnnounced);
			FMassEntitySettingsTestAccess::RebuildProcessorList(*Settings);
		};
		Settings->AddToActiveProcessorsList(DynamicClass);
		AITEST_TRUE("The premise: the activation lists the processor", Settings->ProcessorCDOs.Contains(DynamicCDO));
		AITEST_TRUE("The premise: the activation makes the processor auto-register", DynamicCDO->ShouldAutoAddToGlobalList());

		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the notification reports the processor the settings did not know", CountBroadcastsContaining(AutoCDO), 1);
		AITEST_TRUE("The activated processor is expected to stay listed", Settings->ProcessorCDOs.Contains(DynamicCDO));
		AITEST_EQUAL("The activated processor is expected not to be reported", CountBroadcastsContaining(DynamicCDO), 0);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_SettingsDoesNotReportExplicitlyActivatedClass
	, "System.Mass.LateLoadedProcessors.Settings.DoesNotReportExplicitlyActivatedClass");
#endif // WITH_EDITOR

/** Phase-manager rig on the processing-queue path: an initialized, started manager with one surviving seed and an entity both processors match. */
struct FLateLoadPhaseManagerTestBase : FLateLoadTestBase
{
	TUniquePtr<UE::Mass::Testing::FMassTestProcessingPhaseManager> PhaseManager;
	const UScriptStruct* ModuleFragment = nullptr;
	FMassEntityHandle Entity;
	EMassProcessingPhase Phase = EMassProcessingPhase::MAX;
	IConsoleVariable* UseQueueCVar = nullptr;
	IConsoleVariable* FullyParallelCVar = nullptr;
	bool bSavedUseQueue = true;
	bool bSavedFullyParallel = true;
	FName SavedProcessingPhaseName;
	bool bProcessingPhaseNameChanged = false;
	UObject* PhaseOwner = nullptr;
	TArray<FMassProcessingPhaseConfig> PhaseConfigs;

	bool SetUpPhaseManager(const bool bSeedLateProcessorClass, const bool bReceiveLateLoadedProcessors = true)
	{
		if (SetUpLateLoad() == false)
		{
			return false;
		}

		// the queue path executes a phase only in parallel mode
		UseQueueCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.UseProcessingQueue"));
		FullyParallelCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.FullyParallel"));
		AITEST_NOT_NULL("mass.UseProcessingQueue is expected to exist", UseQueueCVar);
		AITEST_NOT_NULL("mass.FullyParallel is expected to exist", FullyParallelCVar);
		bSavedUseQueue = UseQueueCVar->GetBool();
		bSavedFullyParallel = FullyParallelCVar->GetBool();
		UseQueueCVar->Set(true, ECVF_SetByCode);
		FullyParallelCVar->Set(true, ECVF_SetByCode);

		ModuleFragment = FindObject<UScriptStruct>(ModulePackage, TEXT("MassUnloadingTestFragment_Int"));
		AITEST_NOT_NULL("The module's fragment type is expected to exist", ModuleFragment);
		Entity = EntityManager->CreateEntity(IntsArchetype);
		EntityManager->AddFragmentToEntity(Entity, ModuleFragment);

		Phase = AutoCDO->GetResolvedProcessingPhase();
		AITEST_TRUE("The premise: the processor declares a well-known phase", Phase < EMassProcessingPhase::MAX);

		PhaseOwner = NewObject<UMassTestWorldSubsystem>(GetTransientPackage());
		AddAutoDestroyObject(*PhaseOwner);
		PhaseConfigs.AddDefaulted(static_cast<int32>(EMassProcessingPhase::MAX));
		PhaseConfigs[static_cast<int32>(Phase)].ProcessorCDOs.Add(GetMutableDefault<UMassTestProcessor_Ints>());
		if (bSeedLateProcessorClass)
		{
			PhaseConfigs[static_cast<int32>(Phase)].ProcessorCDOs.Add(AutoCDO);
		}
		PhaseManager = MakeUnique<UE::Mass::Testing::FMassTestProcessingPhaseManager>();
		ReInitialize(bReceiveLateLoadedProcessors);
		PhaseManager->Start(EntityManager.ToSharedRef());
		return true;
	}

	/** Initializes the manager from the rig's own configs, the ones SetUpPhaseManager built, for the first Initialize and every later one. */
	void ReInitialize(const bool bReceiveLateLoadedProcessors)
	{
		PhaseManager->Initialize(*PhaseOwner, PhaseConfigs, bReceiveLateLoadedProcessors
			? EMassPhaseManagerInitFlags::ReceiveLateLoadedProcessors : EMassPhaseManagerInitFlags::None);
	}

	void TriggerPhase()
	{
		const FGraphEventRef TickCompletionEvent = FGraphEvent::CreateGraphEvent();
		const FGraphEventRef PhaseDoneEvent = PhaseManager->TriggerPhase(Phase, /*DeltaTime=*/0.f, TickCompletionEvent);
		TickCompletionEvent->DispatchSubsequents();
		if (PhaseDoneEvent.IsValid())
		{
			PhaseDoneEvent->Wait();
		}
	}

	TArray<UMassProcessor*> GetPhaseChildren(const UClass* Class) const
	{
		TArray<UMassProcessor*> Children;
		const UE::Mass::FPhaseCoordinator& Coordinator = PhaseManager->GetPhaseCoordinator();
		if (const UMassCompositeProcessor* PhaseProcessor = Coordinator.GetPhaseProcessor(Coordinator.GetPhaseHandle(Phase)))
		{
			for (UMassProcessor* Child : PhaseProcessor->GetChildProcessorsView())
			{
				if (Child && Child->GetClass() == Class)
				{
					Children.Add(Child);
				}
			}
		}
		return Children;
	}

	/** Whether the coordinator reports the object to the collector, as it does for every phase's seeds. */
	bool CoordinatorReferences(const UObject* Object) const
	{
		TArray<UObject*> Referenced;
		FReferenceFinder Finder(Referenced, /*InOuter=*/nullptr, /*bInRequireDirectOuter=*/false);
		// through the FGCObject interface: the coordinator's override is protected
		static_cast<FGCObject&>(PhaseManager->GetPhaseCoordinator()).AddReferencedObjects(Finder);
		return Referenced.Contains(Object);
	}

	/** Makes the late processor declare a custom phase name until TearDown. */
	void DeclareCustomPhaseName(const FName PhaseName)
	{
		SavedProcessingPhaseName = AutoCDO->GetProcessingPhaseName();
		bProcessingPhaseNameChanged = true;
		AutoCDO->SetProcessingPhaseName(PhaseName);
	}

	int32 GetModuleFragmentValue() const
	{
		const FStructView Fragment = EntityManager->GetFragmentDataStruct(Entity, ModuleFragment);
		const FIntProperty* ValueProperty = CastField<FIntProperty>(ModuleFragment->FindPropertyByName(TEXT("Value")));
		return (Fragment.IsValid() && ValueProperty) ? ValueProperty->GetPropertyValue_InContainer(Fragment.GetMemory()) : INDEX_NONE;
	}

	virtual void TearDown() override
	{
		if (PhaseManager)
		{
			PhaseManager->Deinitialize();
			PhaseManager.Reset();
		}
		if (bProcessingPhaseNameChanged)
		{
			AutoCDO->SetProcessingPhaseName(SavedProcessingPhaseName);
		}
		if (UseQueueCVar)
		{
			UseQueueCVar->Set(bSavedUseQueue, ECVF_SetByCode);
		}
		if (FullyParallelCVar)
		{
			FullyParallelCVar->Set(bSavedFullyParallel, ECVF_SetByCode);
		}
		FLateLoadTestBase::TearDown();
	}
};

/**
 * A running manager on the processing-queue path instantiates the late processor in its declared phase at the phase's next start,
 * as a seed rather than a dynamic processor, keeps the instance of the phase's other processor, and executes the newcomer through the queue.
 * The seed side is checked in every build; that no dynamic processor was registered is checked only with WITH_MASSENTITY_DEBUG.
 */
struct FLateLoad_PhaseManagerRunsLateProcessorThroughQueue : FLateLoadPhaseManagerTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManager(/*bSeedLateProcessorClass=*/false) == false)
		{
			return false;
		}
		TriggerPhase();
		const TArray<UMassProcessor*> SurvivorsBefore = GetPhaseChildren(UMassTestProcessor_Ints::StaticClass());
		AITEST_EQUAL("The premise: the phase runs one instance of its seed", SurvivorsBefore.Num(), 1);
		AITEST_EQUAL("The premise: the phase does not run the late processor yet", GetPhaseChildren(AutoClass).Num(), 0);
		const int32 ValueBefore = GetModuleFragmentValue();
		AITEST_NOT_EQUAL("The premise: the module fragment's value is readable", ValueBefore, static_cast<int32>(INDEX_NONE));

		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The addition is expected to wait for the phase's next start", GetPhaseChildren(AutoClass).Num(), 0);

		TriggerPhase();
		const TArray<UMassProcessor*> LateInstances = GetPhaseChildren(AutoClass);
		AITEST_EQUAL("The phase is expected to run one instance of the late processor", LateInstances.Num(), 1);
		AITEST_TRUE("The late instance is expected to be a runtime copy, not the CDO", LateInstances[0] != AutoCDO);
		AITEST_TRUE("The phase's other processor is expected to keep its instance"
			, GetPhaseChildren(UMassTestProcessor_Ints::StaticClass()) == SurvivorsBefore);
		AITEST_TRUE("The late processor's CDO is expected to join the phase's seeds", CoordinatorReferences(AutoCDO));
#if WITH_MASSENTITY_DEBUG
		AITEST_FALSE("The late processor is expected to join as a seed, not a dynamic processor"
			, PhaseManager->GetPhaseCoordinator().DebugGetDynamicProcessors().Contains(LateInstances[0]));
#else
		GetTestRunner().AddInfo(TEXT("Without WITH_MASSENTITY_DEBUG the absence of a dynamic processor registration is not checked"));
#endif // WITH_MASSENTITY_DEBUG
		AITEST_EQUAL("The late processor is expected to have executed through the processing queue once", GetModuleFragmentValue(), ValueBefore + 1);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_PhaseManagerRunsLateProcessorThroughQueue
	, "System.Mass.LateLoadedProcessors.PhaseManager.RunsLateProcessorThroughQueue");

/** A manager whose configuration already seeds the late processor's class keeps its one instance, state included, when the broadcast reaches it. */
struct FLateLoad_PhaseManagerKeepsOneInstanceOfSeededClass : FLateLoadPhaseManagerTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManager(/*bSeedLateProcessorClass=*/true) == false)
		{
			return false;
		}
		TriggerPhase();
		const TArray<UMassProcessor*> InstancesBefore = GetPhaseChildren(AutoClass);
		AITEST_EQUAL("The premise: the configured seed runs one instance", InstancesBefore.Num(), 1);

		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the broadcast carried the already-seeded class", CountBroadcastsContaining(AutoCDO), 1);

		TriggerPhase();
		AITEST_TRUE("The phase is expected to keep its single instance of the class", GetPhaseChildren(AutoClass) == InstancesBefore);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_PhaseManagerKeepsOneInstanceOfSeededClass
	, "System.Mass.LateLoadedProcessors.PhaseManager.KeepsOneInstanceOfSeededClass");

/** A manager initialized without EMassPhaseManagerInitFlags::ReceiveLateLoadedProcessors keeps running only what it was configured with. */
struct FLateLoad_PhaseManagerIgnoresLateProcessorWithoutOptIn : FLateLoadPhaseManagerTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManager(/*bSeedLateProcessorClass=*/false, /*bReceiveLateLoadedProcessors=*/false) == false)
		{
			return false;
		}
		TriggerPhase();
		AITEST_EQUAL("The premise: the phase runs one instance of its configured processor"
			, GetPhaseChildren(UMassTestProcessor_Ints::StaticClass()).Num(), 1);
		const int32 ValueBefore = GetModuleFragmentValue();
		AITEST_NOT_EQUAL("The premise: the module fragment's value is readable", ValueBefore, static_cast<int32>(INDEX_NONE));

		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the notification reports the processor", CountBroadcastsContaining(AutoCDO), 1);
		TriggerPhase();
		AITEST_EQUAL("A manager that did not opt in is expected to keep running its configured processor"
			, GetPhaseChildren(UMassTestProcessor_Ints::StaticClass()).Num(), 1);
		AITEST_EQUAL("A manager that did not opt in is expected not to instantiate the late processor", GetPhaseChildren(AutoClass).Num(), 0);
		AITEST_FALSE("A manager that did not opt in is expected not to seed the late processor", CoordinatorReferences(AutoCDO));
		AITEST_EQUAL("A manager that did not opt in is expected not to execute the late processor", GetModuleFragmentValue(), ValueBefore);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_PhaseManagerIgnoresLateProcessorWithoutOptIn
	, "System.Mass.LateLoadedProcessors.PhaseManager.IgnoresLateProcessorWithoutOptIn");

/**
 * A manager initialized again without EMassPhaseManagerInitFlags::ReceiveLateLoadedProcessors drops the late processor
 * an earlier subscription queued but no phase start applied yet, so it runs only what the new initialization configured.
 */
struct FLateLoad_PhaseManagerReInitializeWithoutOptInDropsQueuedProcessor : FLateLoadPhaseManagerTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManager(/*bSeedLateProcessorClass=*/false) == false)
		{
			return false;
		}
		TriggerPhase();
		const int32 ValueBefore = GetModuleFragmentValue();
		AITEST_NOT_EQUAL("The premise: the module fragment's value is readable", ValueBefore, static_cast<int32>(INDEX_NONE));

		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the notification reports the processor", CountBroadcastsContaining(AutoCDO), 1);
		AITEST_EQUAL("The premise: the addition waits for the phase's next start", GetPhaseChildren(AutoClass).Num(), 0);

		ReInitialize(/*bReceiveLateLoadedProcessors=*/false);
		TriggerPhase();
		AITEST_EQUAL("The re-initialized manager is expected to keep running its configured processor"
			, GetPhaseChildren(UMassTestProcessor_Ints::StaticClass()).Num(), 1);
		AITEST_EQUAL("The re-initialized manager is expected not to instantiate the queued late processor", GetPhaseChildren(AutoClass).Num(), 0);
		AITEST_FALSE("The re-initialized manager is expected not to seed the queued late processor", CoordinatorReferences(AutoCDO));
		AITEST_EQUAL("The re-initialized manager is expected not to execute the queued late processor", GetModuleFragmentValue(), ValueBefore);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_PhaseManagerReInitializeWithoutOptInDropsQueuedProcessor
	, "System.Mass.LateLoadedProcessors.PhaseManager.ReInitializeWithoutOptInDropsQueuedProcessor");

/**
 * A re-initialization without EMassPhaseManagerInitFlags::ReceiveLateLoadedProcessors unsubscribes an opted-in manager,
 * and a later Initialize passing the flag again subscribes it anew.
 */
struct FLateLoad_PhaseManagerReInitializeWithOptInReceivesAgain : FLateLoadPhaseManagerTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManager(/*bSeedLateProcessorClass=*/false) == false)
		{
			return false;
		}
		ReInitialize(/*bReceiveLateLoadedProcessors=*/false);
		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the notification reports the processor", CountBroadcastsContaining(AutoCDO), 1);
		TriggerPhase();
		AITEST_EQUAL("An unsubscribed manager is expected not to instantiate the late processor", GetPhaseChildren(AutoClass).Num(), 0);
		AITEST_FALSE("An unsubscribed manager is expected not to seed the late processor", CoordinatorReferences(AutoCDO));

		ReInitialize(/*bReceiveLateLoadedProcessors=*/true);
		// the class was announced above, so it has to be forgotten again for the next registration to report it
		FMassEntitySettingsTestAccess::ForgetProcessorClass(*Settings, AutoClass);
		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the second notification reports the processor", CountBroadcastsContaining(AutoCDO), 2);
		TriggerPhase();
		AITEST_EQUAL("The re-subscribed manager is expected to run one instance of the late processor", GetPhaseChildren(AutoClass).Num(), 1);
		AITEST_TRUE("The re-subscribed manager is expected to seed the late processor", CoordinatorReferences(AutoCDO));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_PhaseManagerReInitializeWithOptInReceivesAgain
	, "System.Mass.LateLoadedProcessors.PhaseManager.ReInitializeWithOptInReceivesAgain");

/** A seed append queued for a phase added with FPhaseCoordinator::RegisterPhase survives an Initialize, which does not redefine that phase. */
struct FLateLoad_PhaseManagerReInitializeKeepsAppendForAppendedPhase : FLateLoadPhaseManagerTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManager(/*bSeedLateProcessorClass=*/false, /*bReceiveLateLoadedProcessors=*/false) == false)
		{
			return false;
		}
		UE::Mass::FPhaseCoordinator& Coordinator = PhaseManager->GetPhaseCoordinator();
		UE::Mass::FPhaseDescriptor AppendedDescriptor;
		AppendedDescriptor.Name = TEXT("LateLoadTestAppendedPhase");
		const UE::Mass::FPhaseHandle AppendedPhase = Coordinator.RegisterPhase(AppendedDescriptor);
		AITEST_TRUE("The premise: the appended phase registers", AppendedPhase.IsValid());
		AITEST_FALSE("The premise: no phase seeds the processor yet", CoordinatorReferences(AutoCDO));

		Coordinator.AppendPhaseSeedProcessors(AppendedPhase, MakeArrayView(&AutoCDO, 1));
		ReInitialize(/*bReceiveLateLoadedProcessors=*/false);
		// any phase start applies the whole queue
		TriggerPhase();
		AITEST_TRUE("The append queued for the appended phase is expected to survive the Initialize and apply", CoordinatorReferences(AutoCDO));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_PhaseManagerReInitializeKeepsAppendForAppendedPhase
	, "System.Mass.LateLoadedProcessors.PhaseManager.ReInitializeKeepsAppendForAppendedPhase");

/** Removing a phase keeps a seed addition queued for another phase, also when the queued processor is one the removed phase ran dynamically. */
struct FLateLoad_PhaseCoordinatorRemovePhaseKeepsOtherPhaseAppend : FLateLoadPhaseManagerTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManager(/*bSeedLateProcessorClass=*/false, /*bReceiveLateLoadedProcessors=*/false) == false)
		{
			return false;
		}
		UE::Mass::FPhaseCoordinator& Coordinator = PhaseManager->GetPhaseCoordinator();
		UE::Mass::FPhaseDescriptor RemovedDescriptor;
		RemovedDescriptor.Name = TEXT("LateLoadTestRemovedPhase");
		const UE::Mass::FPhaseHandle RemovedPhase = Coordinator.RegisterPhase(RemovedDescriptor);
		UE::Mass::FPhaseDescriptor KeptDescriptor;
		KeptDescriptor.Name = TEXT("LateLoadTestKeptPhase");
		const UE::Mass::FPhaseHandle KeptPhase = Coordinator.RegisterPhase(KeptDescriptor);
		AITEST_TRUE("The premise: both phases register", RemovedPhase.IsValid() && KeptPhase.IsValid());

		UMassProcessor* Processor = NewObject<UMassProcessor>(GetTransientPackage(), AutoClass);
		Coordinator.RegisterDynamicProcessor(*Processor, RemovedPhase);
		// any phase start applies the whole queue
		TriggerPhase();
		AITEST_TRUE("The premise: the coordinator holds the processor once it is registered dynamically", CoordinatorReferences(Processor));

		Coordinator.AppendPhaseSeedProcessors(KeptPhase, MakeArrayView(&Processor, 1));
		AITEST_TRUE("The premise: the phase is removed", Coordinator.RemovePhase(RemovedPhase));
		TriggerPhase();
		AITEST_TRUE("The addition queued for the other phase is expected to survive the removal and apply", CoordinatorReferences(Processor));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_PhaseCoordinatorRemovePhaseKeepsOtherPhaseAppend
	, "System.Mass.LateLoadedProcessors.PhaseCoordinator.RemovePhaseKeepsOtherPhaseAppend");

/** Replacing an appended phase's seeds with FPhaseCoordinator::SetPhaseSeedProcessors drops the seed additions queued for it before. */
struct FLateLoad_PhaseCoordinatorSetSeedsDropsQueuedAppend : FLateLoadPhaseManagerTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManager(/*bSeedLateProcessorClass=*/false, /*bReceiveLateLoadedProcessors=*/false) == false)
		{
			return false;
		}
		UE::Mass::FPhaseCoordinator& Coordinator = PhaseManager->GetPhaseCoordinator();
		UE::Mass::FPhaseDescriptor AppendedDescriptor;
		AppendedDescriptor.Name = TEXT("LateLoadTestAppendedPhase");
		const UE::Mass::FPhaseHandle AppendedPhase = Coordinator.RegisterPhase(AppendedDescriptor);
		AITEST_TRUE("The premise: the appended phase registers", AppendedPhase.IsValid());
		AITEST_FALSE("The premise: no phase seeds the processor yet", CoordinatorReferences(AutoCDO));

		Coordinator.AppendPhaseSeedProcessors(AppendedPhase, MakeArrayView(&AutoCDO, 1));
		AITEST_TRUE("The premise: the replacement is accepted", Coordinator.SetPhaseSeedProcessors(AppendedPhase, {}));
		// any phase start applies the whole queue
		TriggerPhase();
		AITEST_FALSE("The addition queued before the replacement is expected to be dropped", CoordinatorReferences(AutoCDO));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_PhaseCoordinatorSetSeedsDropsQueuedAppend
	, "System.Mass.LateLoadedProcessors.PhaseCoordinator.SetSeedsDropsQueuedAppend");

/**
 * A late processor declaring a custom phase name joins the seeds of the phase the manager registered under that name through RegisterDeclaredPhase,
 * and is left out by a manager that registered no such phase.
 */
struct FLateLoad_PhaseManagerResolvesDeclaredPhase : FLateLoadPhaseManagerTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManager(/*bSeedLateProcessorClass=*/false) == false)
		{
			return false;
		}
		const FName DeclaredName = TEXT("LateLoadTestDeclaredPhase");
		DeclareCustomPhaseName(DeclaredName);
		UE::Mass::FPhaseDescriptor Descriptor;
		Descriptor.Name = DeclaredName;
		const UE::Mass::FPhaseHandle DeclaredPhase = PhaseManager->RegisterDeclaredPhase(Descriptor);
		AITEST_TRUE("The premise: the declared phase registers", DeclaredPhase.IsValid());
		AITEST_FALSE("The premise: the declared phase does not seed the unlisted processor yet", CoordinatorReferences(AutoCDO));

		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the notification reports the processor", CountBroadcastsContaining(AutoCDO), 1);
		TriggerPhase();
		AITEST_TRUE("The processor is expected to join the declared phase's seeds", CoordinatorReferences(AutoCDO));
		AITEST_EQUAL("The processor is expected not to join the well-known phase it no longer declares", GetPhaseChildren(AutoClass).Num(), 0);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_PhaseManagerResolvesDeclaredPhase, "System.Mass.LateLoadedProcessors.PhaseManager.ResolvesDeclaredPhase");

struct FLateLoad_PhaseManagerSkipsUndeclaredPhase : FLateLoadPhaseManagerTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpPhaseManager(/*bSeedLateProcessorClass=*/false) == false)
		{
			return false;
		}
		DeclareCustomPhaseName(TEXT("LateLoadTestUndeclaredPhase"));
		UE::Mass::FPhaseDescriptor Descriptor;
		Descriptor.Name = TEXT("LateLoadTestOtherDeclaredPhase");
		AITEST_TRUE("The premise: a declared phase of another name registers", PhaseManager->RegisterDeclaredPhase(Descriptor).IsValid());

		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the notification reports the processor", CountBroadcastsContaining(AutoCDO), 1);
		TriggerPhase();
		AITEST_FALSE("A processor declaring a phase the manager did not register is expected to join no phase", CoordinatorReferences(AutoCDO));
		AITEST_EQUAL("A processor declaring a phase the manager did not register is expected not to run", GetPhaseChildren(AutoClass).Num(), 0);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_PhaseManagerSkipsUndeclaredPhase, "System.Mass.LateLoadedProcessors.PhaseManager.SkipsUndeclaredPhase");

/**
 * A late processor whose class already seeds another member of its declared phase's concurrency group is rejected:
 * the group's merged graph would keep one instance of the class.
 */
struct FLateLoad_PhaseManagerRejectsSeedClassCollidingInGroup : FLateLoadPhaseManagerTestBase
{
	TOptional<UE::Mass::Test::FInProgressTestScope> TestableEnsureScope;

	virtual bool InstantTest() override
	{
		if (SetUpPhaseManager(/*bSeedLateProcessorClass=*/false) == false)
		{
			return false;
		}
		UE::Mass::FPhaseCoordinator& Coordinator = PhaseManager->GetPhaseCoordinator();
		const FName DeclaredName = TEXT("LateLoadTestGroupedDeclaredPhase");
		DeclareCustomPhaseName(DeclaredName);
		UE::Mass::FPhaseDescriptor DeclaredDescriptor;
		DeclaredDescriptor.Name = DeclaredName;
		const UE::Mass::FPhaseHandle DeclaredPhase = PhaseManager->RegisterDeclaredPhase(DeclaredDescriptor);
		AITEST_TRUE("The premise: the declared phase registers", DeclaredPhase.IsValid());

		// an instance rather than the CDO, so a reference to the CDO tells the rejected seed from the peer's
		UMassProcessor* PeerSeed = NewObject<UMassProcessor>(GetTransientPackage(), AutoClass);
		AddAutoDestroyObject(*PeerSeed);
		UE::Mass::FPhaseDescriptor PeerDescriptor;
		PeerDescriptor.Name = TEXT("LateLoadTestGroupPeerPhase");
		PeerDescriptor.SeedProcessors.Add(PeerSeed);
		const UE::Mass::FPhaseHandle PeerPhase = Coordinator.RegisterPhase(PeerDescriptor);
		AITEST_TRUE("The premise: the peer phase registers", PeerPhase.IsValid());
		AITEST_TRUE("The premise: the group forms"
			, Coordinator.RegisterPhaseGroup({ DeclaredPhase, PeerPhase }, TEXT("LateLoadTestGroup")).IsValid());

		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the notification reports the processor", CountBroadcastsContaining(AutoCDO), 1);
		TestableEnsureScope.Emplace();
		GetTestRunner().AddExpectedError(TEXT("already seeds"), EAutomationExpectedErrorFlags::Contains, 1);
		TriggerPhase();
		TestableEnsureScope.Reset();
		AITEST_FALSE("A seed class colliding within the group is expected to be rejected", CoordinatorReferences(AutoCDO));
		AITEST_TRUE("The rejection is expected to leave the peer's seed in place", CoordinatorReferences(PeerSeed));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_PhaseManagerRejectsSeedClassCollidingInGroup
	, "System.Mass.LateLoadedProcessors.PhaseManager.RejectsSeedClassCollidingInGroup");

} // namespace FMassLateLoadedProcessorsTest

UE_ENABLE_OPTIMIZATION_SHIP

