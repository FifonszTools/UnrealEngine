// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ClassUseModules.h"

#include "Containers/Map.h"
#include "Containers/Set.h"
#include "CoreGlobals.h"
#include "Fuel.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "Misc/StringBuilder.h"
#include "Modules/ModuleManager.h"
#include "OnDemandModules.h"
#include "Subsystems/Subsystem.h"
#include "Templates/Function.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

namespace UE::Fuel::ClassUseModules
{
	static bool GEnabled = false;

	enum class EModuleState : uint8
	{
		Started,
		NotStarted,
		NotFound,
	};

	// Script packages whose module has started or can't, and why. Objects are constructed and loaded far more often
	// than modules start, so each package is looked at once.
	static TMap<FName, EModuleState> GSettledScriptPackages;

	// Module libraries loading now, nested. Their static initialization can construct objects, and a module started from
	// there would process the loading library's half-registered types.
	static int32 GLibraryLoadDepth = 0;

	// Modules past their library's load, from the processing of their objects until they report loaded. A module object's
	// constructor can construct objects before the module counts as loaded, and starting it from there would load it a
	// second time. A load that fails leaves its module here, and it isn't tried again.
	static TSet<FName> GModulesLoading;

	static bool StartModuleForScriptPackage(FName ScriptPackage, TFunctionRef<FString()> MakeReason)
	{
		if (const EModuleState* State = GSettledScriptPackages.Find(ScriptPackage))
		{
			return *State == EModuleState::Started;
		}
		const FName Module = FPackageName::GetShortFName(ScriptPackage);
		if (GLibraryLoadDepth > 0 || GModulesLoading.Contains(Module) || IsEngineExitRequested())
		{
			return false;
		}

		EModuleState State = EModuleState::Started;
		if (!FModuleManager::Get().IsModuleLoaded(Module))
		{
			if (!FModuleManager::Get().ModuleExists(*Module.ToString()))
			{
				State = EModuleState::NotFound;
			}
			else if (!OnDemandModules::StartModule(Module, MakeReason()))
			{
				State = EModuleState::NotStarted;
			}
		}
		GSettledScriptPackages.Add(ScriptPackage, State);
		return State == EModuleState::Started;
	}

	bool StartModuleForClass(const UClass* ClassToUse, const TCHAR* Use)
	{
		if (!GEnabled || !IsInGameThread())
		{
			return false;
		}

		const UClass* NativeClass = ClassToUse;
		while (NativeClass && !NativeClass->HasAnyClassFlags(CLASS_Native))
		{
			NativeClass = NativeClass->GetSuperClass();
		}
		if (!NativeClass)
		{
			return false;
		}

		return StartModuleForScriptPackage(NativeClass->GetOutermost()->GetFName(), [ClassToUse, Use]()
		{
			return FString::Printf(TEXT("%s %s"), Use, *ClassToUse->GetName());
		});
	}

	void StartModulesOnClassUse()
	{
		check(IsInGameThread());
		// OnDemandModules starts the module of a script import a load resolves, but only hears about imports resolved on the
		// game thread. A separate async loading thread would resolve them where the module start never runs.
		checkf(!IsAsyncLoadingMultithreaded(), TEXT("Starting modules on use is unsupported with a separate async loading thread: imports it resolves would not start their modules"));
		GEnabled = true;

		const FDelegateHandle LibraryLoadStartingHandle = FCoreDelegates::GetOnModuleLibraryLoadStarting().AddLambda([](FName)
		{
			++GLibraryLoadDepth;
		});
		const FDelegateHandle LibraryObjectsProcessedHandle = FCoreDelegates::GetOnModuleLibraryObjectsProcessed().AddLambda([](FName)
		{
			--GLibraryLoadDepth;
		});
		// A library already loaded as another module's import sends no library notifications, only this one
		const FDelegateHandle ObjectsProcessedHandle = FModuleManager::Get().OnProcessLoadedObjectsCallback().AddLambda([](FName Module, bool)
		{
			GModulesLoading.Add(Module);
		});
		// Not OnObjectConstructed: a module's start can flush async loading, and loader threads constructing objects would
		// wait for that broadcast's lock while the flush waits for them.
		const FDelegateHandle ConstructedHandle = FCoreUObjectDelegates::OnObjectConstructedOnGameThread.AddLambda([](UObject* Object)
		{
			// A load starts the modules of what it constructs before it constructs it (OnDemandModules::StartModulesForPackageLoads).
			// Subsystems are created by their module's start, or on demand without it when their class opts in.
			if (!Object->HasAnyFlags(RF_NeedLoad) && !Object->IsA<USubsystem>())
			{
				StartModuleForClass(Object->GetClass(), TEXT("a new"));
			}
		});
		// Until its module starts, a class may not be registered at all, so a load by path wouldn't find it
		const FDelegateHandle LoadScriptObjectHandle = FCoreUObjectDelegates::OnLoadScriptObject.AddLambda([](FName ScriptPackage, FStringView ObjectName)
		{
			// A module started inside another module's change notification would run its whole startup under that
			// notification's lock, ahead of the listeners still to hear of the change, which can deadlock. The load finds
			// only what is registered already, and the next one outside a notification starts the module.
			if (FModuleManager::IsBroadcastingModulesChanged())
			{
				return;
			}
			// Unlike a constructed object's class, a path can name a module that isn't there yet: a plugin mounted later can
			// bring it, so a module that wasn't found is looked for again. A wildcard would make the module manager match it
			// against every module it knows, and a nested package (/Script/A/B) is no module's.
			const EModuleState* State = GSettledScriptPackages.Find(ScriptPackage);
			if (!State || *State == EModuleState::NotFound)
			{
				const FName Module = FPackageName::GetShortFName(ScriptPackage);
				FNameBuilder ModuleName(Module);
				const FNameBuilder PackageName(ScriptPackage);
				int32 CharIndex = INDEX_NONE;
				if (PackageName.ToView() != WriteToString<256>(TEXT("/Script/"), ModuleName.ToView()).ToView()
					|| ModuleName.ToView().FindChar(TEXT('*'), CharIndex) || ModuleName.ToView().FindChar(TEXT('?'), CharIndex)
					|| (!FModuleManager::Get().IsModuleLoaded(Module) && !FModuleManager::Get().ModuleExists(*ModuleName)))
				{
					return;
				}
				GSettledScriptPackages.Remove(ScriptPackage);
			}
			StartModuleForScriptPackage(ScriptPackage, [ScriptPackage, ObjectName]()
			{
				return FString(WriteToString<256>(TEXT("a load of "), ScriptPackage, TEXT("."), ObjectName).ToView());
			});
		});
		// A module unloaded while the host runs is started again by its next use
		const FDelegateHandle ModulesChangedHandle = FModuleManager::Get().OnModulesChanged().AddLambda([](FName Module, EModuleChangeReason Reason)
		{
			if (Reason == EModuleChangeReason::ModuleLoaded)
			{
				GModulesLoading.Remove(Module);
			}
			else if (Reason == EModuleChangeReason::ModuleUnloaded)
			{
				GSettledScriptPackages.Remove(FName(WriteToString<256>(TEXT("/Script/"), Module).ToView()));
			}
		});
		AddShutdownCleanup(TEXT("class use module start"), [LibraryLoadStartingHandle, LibraryObjectsProcessedHandle, ObjectsProcessedHandle, ConstructedHandle, LoadScriptObjectHandle, ModulesChangedHandle]()
		{
			FModuleManager::Get().OnModulesChanged().Remove(ModulesChangedHandle);
			FCoreUObjectDelegates::OnLoadScriptObject.Remove(LoadScriptObjectHandle);
			FCoreUObjectDelegates::OnObjectConstructedOnGameThread.Remove(ConstructedHandle);
			FModuleManager::Get().OnProcessLoadedObjectsCallback().Remove(ObjectsProcessedHandle);
			FCoreDelegates::GetOnModuleLibraryObjectsProcessed().Remove(LibraryObjectsProcessedHandle);
			FCoreDelegates::GetOnModuleLibraryLoadStarting().Remove(LibraryLoadStartingHandle);
			GEnabled = false;
			GSettledScriptPackages.Empty();
			GModulesLoading.Empty();
			GLibraryLoadDepth = 0;
		});
	}
}
