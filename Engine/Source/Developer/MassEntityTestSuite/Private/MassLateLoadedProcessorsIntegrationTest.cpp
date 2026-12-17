// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Algo/Count.h"
#include "Async/Async.h"
#include "Async/TaskGraphInterfaces.h"
#include "Mass/ModuleElementLedger.h"
#include "Mass/Processor.h"
#include "MassEntitySettings.h"
#include "MassLateLoadTestUtils.h"
#include "Misc/CoreDelegates.h"
#include "Misc/ScopeExit.h"
#include "ModuleElementLedgerImpl.h"
#include "UObject/UObjectGlobals.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace FMassLateLoadedProcessorsIntegrationTest
{

using UE::Mass::Test::LateLoad::FLateLoadTestBase;

/**
 * The settings across a Live Coding replacement of a processor class.
 * Live Coding cannot run under automation, so this replays the state changes of its reload, in their order, on the sacrificial module.
 * In a reload, the registration renames the old class into the transient package, and the replacement registers at the old class's path.
 * The compiled-in registration broadcast follows under no module name, and reinstancing then flags the old class CLASS_NewerVersionExists.
 * ReloadComplete is broadcast last, followed by a garbage collection.
 * The registration and ReloadComplete coalesce into the one load notification the begin frame delivers,
 * so the settings rebuild once, on the final state.
 * Replayed here: the two renames, the registration broadcast, the flag, and the begin-frame notification.
 * The module's dynamic processor class, made to auto-register, stands in for the replacement.
 * Not replayed: the reload's unrooting of the old CDO, its CDO swap, the ReloadComplete broadcast and the collection after it;
 * Ledger.QueuesNotificationOnReloadComplete covers the broadcast's queuing.
 */
struct FLateLoad_SettingsLiveCodingReplacementIsNotAnnouncedAgain : FLateLoadTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpLateLoad() == false || SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the first notification reports the processor", CountBroadcastsContaining(AutoCDO), 1);
		UClass* ReplacementClass = FindObject<UClass>(ModulePackage, TEXT("MassUnloadingTestDynamicProcessor"));
		AITEST_NOT_NULL("The module's stand-in replacement class is expected to exist", ReplacementClass);
		UMassProcessor* ReplacementCDO = Cast<UMassProcessor>(ReplacementClass->GetDefaultObject());
		AITEST_NOT_NULL("The stand-in replacement's CDO is expected to exist", ReplacementCDO);
		AITEST_FALSE("The premise: the stand-in does not auto-register", ReplacementCDO->ShouldAutoAddToGlobalList());
		const bool bSettingsRootCDO = DoSettingsRootAutoCDO();
		if (bSettingsRootCDO == false)
		{
			GetTestRunner().AddInfo(TEXT("The settings do not root the processor's CDO in this run, so the root release is not exercised"));
		}
		AITEST_EQUAL("The premise: the settings track a root on the listed old CDO exactly when they root it"
			, FMassEntitySettingsTestAccess::IsListedRoot(*Settings, *AutoCDO), bSettingsRootCDO);
		AITEST_EQUAL("The premise: the listed old CDO is rooted exactly when the settings or another owner root it"
			, AutoCDO->IsRooted(), bSettingsRootCDO || bAutoCDORootedByOthers);
		const FName OldName = AutoClass->GetFName();
		const FName ReplacementName = ReplacementClass->GetFName();
		const FTopLevelAssetPath OldPath = AutoClass->GetClassPathName();
		const int32 BroadcastsBefore = AddedBroadcasts.Num();
		constexpr ERenameFlags RenameFlags = REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty;

		// registered ahead of every edit below: the replacement gives the path back before the old class reclaims it
		ON_SCOPE_EXIT
		{
			if (ReplacementClass->GetFName() != ReplacementName)
			{
				ReplacementClass->Rename(*ReplacementName.ToString(), ModulePackage, RenameFlags);
			}
			FMassEntitySettingsTestAccess::SetAutoRegisterWithoutPersisting(*ReplacementCDO, false);
			AutoClass->ClassFlags &= ~CLASS_NewerVersionExists;
			if (AutoClass->GetOuter() != ModulePackage)
			{
				AutoClass->Rename(*OldName.ToString(), ModulePackage, RenameFlags);
			}
			// drains a notification an early return left pending
			Ledger->NotifyLoadParticipants();
		};

		AutoClass->Rename(*FString::Printf(TEXT("LIVECODING_%s_0"), *OldName.ToString()), GetTransientPackage(), RenameFlags);
		AITEST_TRUE("The premise: the stand-in's auto-registration is writable"
			, FMassEntitySettingsTestAccess::SetAutoRegisterWithoutPersisting(*ReplacementCDO, true));
		ReplacementClass->Rename(*OldName.ToString(), ModulePackage, RenameFlags);
		AITEST_TRUE("The premise: the replacement takes the old class's path", ReplacementClass->GetClassPathName() == OldPath);

		// under no module name, as Live Coding's ProcessNewlyLoadedUObjects broadcasts it, so the ledger builds no package record
		FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.Broadcast(NAME_None, ECompiledInUObjectsRegisteredStatus::PostCDO);
		AITEST_TRUE("The premise: the registration leaves a notification pending", Ledger->IsLoadNotificationPending());
		AITEST_TRUE("The premise: nothing rebuilds the list before the begin frame", Settings->ProcessorCDOs.Contains(AutoCDO));
		AutoClass->ClassFlags |= CLASS_NewerVersionExists;

		// the begin-frame handler, called directly rather than through the engine-wide delegate
		Ledger->NotifyLoadParticipants();
		AITEST_FALSE("The reinstanced old class is expected to be dropped", Settings->ProcessorCDOs.Contains(AutoCDO));
		AITEST_EQUAL("The reinstanced old class's CDO is expected to keep only the root the settings did not take"
			, AutoCDO->IsRooted(), bAutoCDORootedByOthers);
		const int32 NumListedAtPath = static_cast<int32>(Algo::CountIf(Settings->ProcessorCDOs, [&OldPath](const TObjectPtr<UMassProcessor>& CDO)
			{
				return CDO && CDO->GetClass()->GetClassPathName() == OldPath;
			}));
		AITEST_EQUAL("The path is expected to be listed once, by the replacement", NumListedAtPath, 1);
		AITEST_TRUE("The replacement is expected to be listed", Settings->ProcessorCDOs.Contains(ReplacementCDO));
		AITEST_EQUAL("The replacement is expected not to be announced again under the path the old class announced"
			, AddedBroadcasts.Num(), BroadcastsBefore);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_SettingsLiveCodingReplacementIsNotAnnouncedAgain
	, "System.Mass.LateLoadedProcessors.Settings.LiveCodingReplacementIsNotAnnouncedAgain");

#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
using UE::Mass::Test::LateLoad::FCountingLoadParticipant;

#if WITH_RELOAD
/**
 * A live ledger records a load notification when a reload completes, the point at which reinstancing has flagged the replaced classes,
 * and delivers it from the begin frame.
 * The ledger is a swap-created live instance, and ReloadCompleteDelegate's other subscribers are set aside, so the broadcast reaches only it.
 */
struct FLateLoad_LedgerQueuesNotificationOnReloadComplete : FAITestBase
{
	virtual bool InstantTest() override
	{
		FCoreUObjectDelegates::FReloadCompleteDelegate StashedSubscribers = MoveTemp(FCoreUObjectDelegates::ReloadCompleteDelegate);
		FCoreUObjectDelegates::ReloadCompleteDelegate.Clear();
		// declared ahead of the swap, so the swap-created ledger is gone and unsubscribed before the subscribers return
		ON_SCOPE_EXIT
		{
			FCoreUObjectDelegates::ReloadCompleteDelegate = MoveTemp(StashedSubscribers);
		};
		UE::Mass::FScopedLedgerSwap LedgerSwap;
		UE::Mass::FModuleElementLedger& Ledger = UE::Mass::FModuleElementLedger::Get();
		AITEST_TRUE("The premise: the live ledger subscribes to ReloadCompleteDelegate"
			, FCoreUObjectDelegates::ReloadCompleteDelegate.IsBoundToObject(&Ledger));

		FCountingLoadParticipant Participant(Ledger);
		AITEST_TRUE("The premise: the load participant registers", Participant.Handle.IsValid());
		AITEST_FALSE("The premise: nothing is pending", Ledger.IsLoadNotificationPending());

		FCoreUObjectDelegates::ReloadCompleteDelegate.Broadcast(EReloadCompleteReason::None);
		AITEST_TRUE("A completed reload is expected to leave a notification pending", Ledger.IsLoadNotificationPending());
		AITEST_TRUE("A completed reload is expected to bind the begin frame", FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));
		AITEST_EQUAL("Nothing is expected to be delivered before the begin frame", Participant.NotificationCount, 0);

		// the begin-frame handler, called directly rather than through the engine-wide delegate
		Ledger.NotifyLoadParticipants();
		AITEST_EQUAL("The begin frame is expected to deliver the notification once", Participant.NotificationCount, 1);
		AITEST_FALSE("The handler is expected to unbind itself", FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_LedgerQueuesNotificationOnReloadComplete
	, "System.Mass.LateLoadedProcessors.Ledger.QueuesNotificationOnReloadComplete");
#endif // WITH_RELOAD

/**
 * A live ledger recording a registration off the game thread binds the begin frame from a game-thread task, not from the recording thread.
 * The ledger is a swap-created live instance, the one the task's identity check accepts.
 */
struct FLateLoad_LedgerBindsBeginFrameFromOffGameThreadRecord : FAITestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::FScopedLedgerSwap LedgerSwap;
		UE::Mass::FModuleElementLedger& Ledger = UE::Mass::FModuleElementLedger::Get();
		FCountingLoadParticipant Participant(Ledger);
		AITEST_TRUE("The premise: the load participant registers", Participant.Handle.IsValid());

		// no module name, so no package record is built; the handler still requests an element-type sweep
		bool bRecordedOnGameThread = true;
		Async(EAsyncExecution::ThreadPool, [&Ledger, &bRecordedOnGameThread]()
			{
				bRecordedOnGameThread = IsInGameThread();
				Ledger.OnCompiledInUObjectsRegistered(NAME_None, ECompiledInUObjectsRegisteredStatus::PostCDO);
			}).Wait();
		AITEST_FALSE("The premise: the registration is recorded off the game thread", bRecordedOnGameThread);
		AITEST_TRUE("The off-thread registration is expected to leave a notification pending", Ledger.IsLoadNotificationPending());
		AITEST_FALSE("The recording thread is expected not to bind the begin frame", FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));

		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		AITEST_TRUE("The game-thread task is expected to bind the begin frame", FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));

		// the begin-frame handler, called directly rather than through the engine-wide delegate
		Ledger.NotifyLoadParticipants();
		AITEST_EQUAL("The handler is expected to deliver the notification once", Participant.NotificationCount, 1);
		AITEST_FALSE("The handler is expected to unbind itself", FCoreDelegates::OnBeginFrame.IsBoundToObject(&Ledger));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_LedgerBindsBeginFrameFromOffGameThreadRecord
	, "System.Mass.LateLoadedProcessors.Ledger.BindsBeginFrameFromOffGameThreadRecord");

/**
 * A load participant registering with a ledger revived off the game thread is notified once the deferred initialization completes,
 * since the registrations that initialization backfills reached no participant.
 * The ledger is a swap-created live instance, the one the deferred task's identity check accepts.
 */
struct FLateLoad_LedgerNotifiesParticipantOfDeferredInitialization : FAITestBase
{
	virtual bool InstantTest() override
	{
		UE::Mass::FScopedLedgerSwap LedgerSwap;
		UE::Mass::FModuleElementLedger& Ledger = UE::Mass::FModuleElementLedger::Get();
		UE::Mass::FModuleElementLedger::RetireInstance();
		AITEST_TRUE("The premise: the ledger is retired", Ledger.IsRetired());

		// a game-thread Get() would complete the initialization synchronously, so the revival and the registration both run off it
		bool bRevivedOnGameThread = true;
		TOptional<FCountingLoadParticipant> Participant;
		Async(EAsyncExecution::ThreadPool, [&Participant, &bRevivedOnGameThread]()
			{
				bRevivedOnGameThread = IsInGameThread();
				Participant.Emplace(UE::Mass::FModuleElementLedger::Get());
			}).Wait();
		AITEST_FALSE("The premise: the ledger is revived off the game thread", bRevivedOnGameThread);
		AITEST_TRUE("The premise: the revival reuses the retired instance", UE::Mass::FModuleElementLedger::TryGet() == &Ledger);
		AITEST_TRUE("The premise: the load participant registers before the initialization completes", Participant->Handle.IsValid());
		AITEST_FALSE("The premise: nothing is pending before the initialization completes", Ledger.IsLoadNotificationPending());

		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		AITEST_TRUE("The completed initialization is expected to leave a notification pending", Ledger.IsLoadNotificationPending());

		Ledger.NotifyLoadParticipants();
		AITEST_EQUAL("The participant is expected to be notified once", Participant->NotificationCount, 1);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_LedgerNotifiesParticipantOfDeferredInitialization
	, "System.Mass.LateLoadedProcessors.Ledger.NotifiesParticipantOfDeferredInitialization");
#endif // UE_WITH_MASS_TYPE_LEDGER_DEBUG

} // namespace FMassLateLoadedProcessorsIntegrationTest

UE_ENABLE_OPTIMIZATION_SHIP
