// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AITestsCommon.h"
#include "Algo/Count.h"
#include "Mass/ModuleElementLedger.h"
#include "Mass/ObserverProcessor.h"
#include "Mass/ObserverRegistry.h"
#include "Mass/Processor.h"
#include "MassEntitySettings.h"
#include "MassEntitySettingsInternal.h"
#include "MassEntityTestTypes.h"
#include "MassUnloadingTestUtils.h"
#include "Misc/NotNull.h"
#include "ModuleElementLedgerImpl.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"

/** Reaches the settings' late-registration bookkeeping, which the real module load the tests simulate would otherwise leave order-dependent. */
struct FMassEntitySettingsTestAccess
{
	/** Makes the settings treat the class as never listed, so the next load notification reports it as new. */
	static void ForgetProcessorClass(UMassEntitySettings& Settings, const UClass* Class)
	{
		Settings.ProcessorCDOs.RemoveAll([&Settings, Class](const TObjectPtr<UMassProcessor>& CDO)
			{
				if (CDO && CDO->GetClass() == Class)
				{
					ReleaseListedRoot(Settings, *CDO);
					return true;
				}
				return false;
			});
		Settings.RebuildPhaseBuckets();
		Settings.AnnouncedProcessorClassPaths.Remove(Class->GetClassPathName());
		Settings.DeadProcessorClasses.Remove(TObjectKey<UClass>(Class));
	}

	/**
	 * Undoes a simulated unload of the package: its classes stop being dead, the rebuilt list holds Class again without announcing it,
	 * and the phases are rebuilt from the restored buckets.
	 */
	static void RestoreProcessorClasses(UMassEntitySettings& Settings, const UPackage* Package, const UClass* Class)
	{
		ForEachObjectWithPackage(Package, [&Settings](UObject* Object)
			{
				Settings.DeadProcessorClasses.Remove(TObjectKey<UClass>(Cast<UClass>(Object)));
				return true;
			}, EGetObjectsFlags::None);
		Settings.AnnouncedProcessorClassPaths.Add(Class->GetClassPathName());
		Settings.BuildProcessorList();
		Settings.BuildPhases();
	}

	/** Roots CDO and records the root as the settings' own, unconditionally and even when CDO is already rooted, so a drop releases it. */
	static void AddListedRoot(UMassEntitySettings& Settings, UMassProcessor& CDO)
	{
		CDO.AddToRoot();
		Settings.RootedProcessorCDOs.Add(&CDO);
	}

	static bool IsListedRoot(const UMassEntitySettings& Settings, const UMassProcessor& CDO)
	{
		return Settings.RootedProcessorCDOs.Contains(&CDO);
	}

	/** Releases the root the settings track for CDO, if they track one. */
	static void ReleaseListedRoot(UMassEntitySettings& Settings, UMassProcessor& CDO)
	{
		if (Settings.RootedProcessorCDOs.Remove(&CDO) > 0)
		{
			CDO.RemoveFromRoot();
		}
	}

	static bool IsDead(const UMassEntitySettings& Settings, const UClass* Class)
	{
		return Settings.DeadProcessorClasses.Contains(TObjectKey<UClass>(Class));
	}

	/** Stands in for the collection of an unloaded class and its remount as a new class under the same path. */
	static void ForgetDeath(UMassEntitySettings& Settings, const UClass* Class)
	{
		Settings.DeadProcessorClasses.Remove(TObjectKey<UClass>(Class));
	}

	static bool IsAnnounced(const UMassEntitySettings& Settings, const UClass* Class)
	{
		return Settings.AnnouncedProcessorClassPaths.Contains(Class->GetClassPathName());
	}

	static void SetAnnounced(UMassEntitySettings& Settings, const UClass* Class, const bool bAnnounced)
	{
		if (bAnnounced)
		{
			Settings.AnnouncedProcessorClassPaths.Add(Class->GetClassPathName());
		}
		else
		{
			Settings.AnnouncedProcessorClassPaths.Remove(Class->GetClassPathName());
		}
	}

	/** Lets the next rebuild warn about the deprecated class again, which the settings otherwise do once per class path per process. */
	static void ForgetDeprecationWarning(UMassEntitySettings& Settings, const UClass* Class)
	{
#if !NO_LOGGING
		Settings.WarnedDeprecatedProcessorClassPaths.Remove(Class->GetClassPathName());
#endif // !NO_LOGGING
	}

#if !NO_LOGGING
	static bool HasWarnedAboutDeprecation(const UMassEntitySettings& Settings, const UClass* Class)
	{
		return Settings.WarnedDeprecatedProcessorClassPaths.Contains(Class->GetClassPathName());
	}
#endif // !NO_LOGGING

	/**
	 * Writes the CDO's auto-registration flag without UMassProcessor::SetShouldAutoRegisterWithGlobalList,
	 * which, where WITH_EDITOR is set, also persists it to the project's DefaultMass.ini.
	 * @return false if the property was not found
	 */
	static bool SetAutoRegisterWithoutPersisting(UMassProcessor& CDO, const bool bAutoRegister)
	{
		const FBoolProperty* AutoRegisterProperty = CastField<FBoolProperty>(
			UMassProcessor::StaticClass()->FindPropertyByName(TEXT("bAutoRegisterWithProcessingPhases")));
		if (AutoRegisterProperty == nullptr)
		{
			return false;
		}
		AutoRegisterProperty->SetPropertyValue_InContainer(&CDO, bAutoRegister);
		return true;
	}

	/** Sets the editor-only settings-page visibility flag; false where the build compiles the property out. */
	static bool SetCanShowUpInSettings(UMassProcessor& CDO, const bool bCanShowUp)
	{
		const FBoolProperty* CanShowUpProperty = CastField<FBoolProperty>(
			UMassProcessor::StaticClass()->FindPropertyByName(TEXT("bCanShowUpInSettings")));
		if (CanShowUpProperty == nullptr)
		{
			return false;
		}
		CanShowUpProperty->SetPropertyValue_InContainer(&CDO, bCanShowUp);
		return true;
	}

	static void RebuildProcessorList(UMassEntitySettings& Settings)
	{
		Settings.BuildProcessorList();
	}

	/**
	 * Moves the OnProcessorsAdded subscribers out into OutStash, so the test's broadcasts reach only what subscribes during it.
	 * Valid only while no outside subscriber unsubscribes before RestoreOnProcessorsAdded, which instant tests guarantee.
	 */
	static void IsolateOnProcessorsAdded(UMassEntitySettings& Settings
		, UE::Mass::Settings::Private::FProcessorsAddedAccess::FOnProcessorsAdded& OutStash)
	{
		OutStash = MoveTemp(Settings.OnProcessorsAdded);
		Settings.OnProcessorsAdded.Clear();
	}

	static void RestoreOnProcessorsAdded(UMassEntitySettings& Settings
		, UE::Mass::Settings::Private::FProcessorsAddedAccess::FOnProcessorsAdded& Stash)
	{
		Settings.OnProcessorsAdded = MoveTemp(Stash);
	}
};

namespace UE::Mass::Test::LateLoad
{

using UE::Mass::Settings::Private::FProcessorsAddedAccess;

/**
 * Shared rig: the sacrificial module loaded, its auto-registering processor made unknown to the settings,
 * and the live ledger's pending notification drained so each test's notification is its own.
 * The settings' OnProcessorsAdded subscribers are set aside for the test, so the worlds already running never receive the fodder processor.
 */
struct FLateLoadTestBase : FEntityTestBase
{
	UPackage* ModulePackage = nullptr;
	UClass* AutoClass = nullptr;
	UMassProcessor* AutoCDO = nullptr;
	UMassEntitySettings* Settings = nullptr;
	UE::Mass::FModuleElementLedger* Ledger = nullptr;
	TArray<TArray<UMassProcessor*>> AddedBroadcasts;
	FDelegateHandle AddedHandle;
	FProcessorsAddedAccess::FOnProcessorsAdded StashedSubscribers;
	bool bSubscribersIsolated = false;
	/** Whether the processor's CDO carried a root the settings did not take at setup: the engine roots the objects the initial load leaves. */
	bool bAutoCDORootedByOthers = false;

	bool SetUpLateLoad()
	{
		Settings = GetMutableDefault<UMassEntitySettings>();
		AITEST_TRUE("The settings are expected to have built their processor list", Settings->HasBuiltProcessorList());
		Ledger = UE::Mass::FModuleElementLedger::TryGet();
		AITEST_NOT_NULL("The live ledger is expected to exist", Ledger);

		// another module's pending notification still reaches the real subscribers; only what the module's own load records is isolated
		Ledger->NotifyLoadParticipants();
		FMassEntitySettingsTestAccess::IsolateOnProcessorsAdded(*Settings, StashedSubscribers);
		bSubscribersIsolated = true;
		AITEST_NOT_NULL("MassUnloadingTestModule is expected to load", UE::Mass::Test::UnloadingModule::LoadTestTypesModule());
		Ledger->NotifyLoadParticipants();

		ModulePackage = FindPackage(nullptr, UE::Mass::Test::UnloadingModule::ScriptPackagePath);
		AITEST_NOT_NULL("MassUnloadingTestModule's script package is expected to exist", ModulePackage);
		AutoClass = FindObject<UClass>(ModulePackage, TEXT("MassUnloadingTestAutoProcessor"));
		AITEST_NOT_NULL("The module's auto-registering processor class is expected to exist", AutoClass);
		AutoCDO = Cast<UMassProcessor>(AutoClass->GetDefaultObject());
		AITEST_NOT_NULL("The auto-registering processor's CDO is expected to exist", AutoCDO);
		AITEST_TRUE("The premise: the processor auto-registers", AutoCDO->ShouldAutoAddToGlobalList());

		FMassEntitySettingsTestAccess::ForgetProcessorClass(*Settings, AutoClass);
		AITEST_FALSE("The premise: the settings no longer list the processor", Settings->ProcessorCDOs.Contains(AutoCDO));
		bAutoCDORootedByOthers = AutoCDO->IsRooted();

		AddedHandle = FProcessorsAddedAccess::GetOnProcessorsAdded(*Settings).AddLambda([this](TConstArrayView<UMassProcessor*> AddedCDOs)
			{
				AddedBroadcasts.Emplace(AddedCDOs);
			});
		return true;
	}

	/** The real load path: the module's terminal registration broadcast, then the ledger's begin-frame notification. */
	bool SimulateLateRegistration()
	{
		UE::Mass::Test::UnloadingModule::BroadcastRegisteredFor(UE::Mass::Test::UnloadingModule::ModuleName);
		AITEST_TRUE("The registration is expected to leave a load notification pending", Ledger->IsLoadNotificationPending());
		Ledger->NotifyLoadParticipants();
		return true;
	}

	/**
	 * Whether a rebuild listing the processor makes the settings root its CDO, going by the root state the rig found at setup.
	 * They root only a collectable, unrooted CDO, and only while the GC disregards the settings themselves.
	 */
	bool DoSettingsRootAutoCDO() const
	{
		return GUObjectArray.IsDisregardForGC(Settings) && GUObjectArray.IsDisregardForGC(AutoCDO) == false && bAutoCDORootedByOthers == false;
	}

	/** Drops the root the settings track for CDO, if any, and leaves CDO rooted exactly when bRooted. */
	void RestoreRoot(TNotNull<UMassProcessor*> CDO, bool bRooted) const
	{
		FMassEntitySettingsTestAccess::ReleaseListedRoot(*Settings, *CDO);
		if (bRooted && CDO->IsRooted() == false)
		{
			CDO->AddToRoot();
		}
		else if (bRooted == false && CDO->IsRooted())
		{
			CDO->RemoveFromRoot();
		}
	}

	/** @return a listed CDO other than the processor's, one whose root the settings track if there is one, or nullptr if no other CDO is listed */
	UMassProcessor* FindOtherListedCDO() const
	{
		const TObjectPtr<UMassProcessor>* OtherCDO = Settings->ProcessorCDOs.FindByPredicate([this](const TObjectPtr<UMassProcessor>& CDO)
			{
				return CDO != AutoCDO && FMassEntitySettingsTestAccess::IsListedRoot(*Settings, *CDO);
			});
		if (OtherCDO == nullptr)
		{
			OtherCDO = Settings->ProcessorCDOs.FindByPredicate([this](const TObjectPtr<UMassProcessor>& CDO)
				{
					return CDO != AutoCDO;
				});
		}
		return OtherCDO ? OtherCDO->Get() : nullptr;
	}

	int32 CountBroadcastsContaining(const UMassProcessor* CDO) const
	{
		return static_cast<int32>(Algo::CountIf(AddedBroadcasts, [CDO](const TArray<UMassProcessor*>& Broadcast)
			{
				return Broadcast.Contains(CDO);
			}));
	}

	virtual void TearDown() override
	{
		if (Settings && AddedHandle.IsValid())
		{
			FProcessorsAddedAccess::GetOnProcessorsAdded(*Settings).Remove(AddedHandle);
		}
		if (Settings && ModulePackage && AutoClass)
		{
			FMassEntitySettingsTestAccess::RestoreProcessorClasses(*Settings, ModulePackage, AutoClass);
		}
		if (ModulePackage)
		{
			// a simulated unload sweeps the module's observer out of the registry, and only its CDO's creation registers it
			UClass* ObserverClass = FindObject<UClass>(ModulePackage, TEXT("MassUnloadingTestObserver"));
			if (const UMassObserverProcessor* ObserverCDO = ObserverClass ? Cast<UMassObserverProcessor>(ObserverClass->GetDefaultObject()) : nullptr)
			{
				for (const UScriptStruct* ObservedType : ObserverCDO->GetObservedTypes())
				{
					UMassObserverRegistry::GetMutable().RegisterObserver(ObservedType, ObserverCDO->GetObservedOperations(), ObserverClass);
				}
			}
		}
		if (Settings && bSubscribersIsolated)
		{
			FMassEntitySettingsTestAccess::RestoreOnProcessorsAdded(*Settings, StashedSubscribers);
		}
		FEntityTestBase::TearDown();
	}
};

#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
/** Counts the load notifications a ledger delivers to one participant, unregistering it at scope exit. */
struct FCountingLoadParticipant
{
	UE::Mass::FModuleElementLedger& Ledger;
	UE::Mass::FModuleLoadParticipantHandle Handle;
	int32 NotificationCount = 0;

	UE_NONCOPYABLE(FCountingLoadParticipant);

	explicit FCountingLoadParticipant(UE::Mass::FModuleElementLedger& InLedger)
		: Ledger(InLedger)
	{
		Handle = Ledger.RegisterLoadParticipant([this]()
			{
				++NotificationCount;
			}, TEXT("LateLoadCountingParticipant"));
	}

	~FCountingLoadParticipant()
	{
		Ledger.UnregisterLoadParticipant(Handle);
	}
};
#endif // UE_WITH_MASS_TYPE_LEDGER_DEBUG

} // namespace UE::Mass::Test::LateLoad
