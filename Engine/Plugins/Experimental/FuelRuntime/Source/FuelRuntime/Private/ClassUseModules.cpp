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
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

namespace UE::Fuel::ClassUseModules
{
	static bool GEnabled = false;

	// Script packages whose module has started, or can't, by whether it has. Objects are constructed far more often than
	// modules start, so each package is looked at once.
	static TMap<FName, bool> GSettledScriptPackages;

	// Module libraries loading now, nested. Their static initialization can construct objects, and a module started from
	// there would process the loading library's half-registered types.
	static int32 GLibraryLoadDepth = 0;

	// Modules past their library's load, from the processing of their objects until they report loaded. A module object's
	// constructor can construct objects before the module counts as loaded, and starting it from there would load it a
	// second time. A load that fails leaves its module here, and it isn't tried again.
	static TSet<FName> GModulesLoading;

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

		const FName ScriptPackage = NativeClass->GetOutermost()->GetFName();
		if (const bool* bStarted = GSettledScriptPackages.Find(ScriptPackage))
		{
			return *bStarted;
		}
		const FName Module = FPackageName::GetShortFName(ScriptPackage);
		if (GLibraryLoadDepth > 0 || GModulesLoading.Contains(Module) || IsEngineExitRequested())
		{
			return false;
		}

		bool bStarted = FModuleManager::Get().IsModuleLoaded(Module);
		if (!bStarted && FModuleManager::Get().ModuleExists(*Module.ToString()))
		{
			const FString Reason = FString::Printf(TEXT("%s %s"), Use, *ClassToUse->GetName());
			bStarted = OnDemandModules::StartModule(Module, Reason);
		}
		GSettledScriptPackages.Add(ScriptPackage, bStarted);
		return bStarted;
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
		AddShutdownCleanup(TEXT("class use module start"), [LibraryLoadStartingHandle, LibraryObjectsProcessedHandle, ObjectsProcessedHandle, ConstructedHandle, ModulesChangedHandle]()
		{
			FModuleManager::Get().OnModulesChanged().Remove(ModulesChangedHandle);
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
