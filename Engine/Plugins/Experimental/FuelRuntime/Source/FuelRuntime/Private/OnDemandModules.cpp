// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnDemandModules.h"

#include "Algo/AnyOf.h"
#include "Algo/StableSort.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Engine/AssetManager.h"
#include "FuelPythonSupport.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IPluginManager.h"
#include "IPythonScriptPlugin.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/ConfigContext.h"
#include "Misc/ConfigUtilities.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/ScopeExit.h"
#include "ModuleDescriptor.h"
#include "Modules/ModuleManager.h"
#include "PluginDescriptor.h"
#include "PluginReferenceDescriptor.h"
#include "Fuel.h"
#include "UObject/Class.h"
#include "UObject/CoreRedirects.h"
#include "UObject/Package.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UObjectGlobals.h"

#include <atomic>

namespace UE::Fuel::OnDemandModules
{
	// Modules that failed to load. Never asked for again: a failed load frees the module's DLL, and loading it a second
	// time re-registers its classes, which is fatal.
	static TSet<FName> GFailedModules;

	// Modules started by anyone, on any thread. Only a module starting registers new classes, so a package whose
	// dependencies the asset registry held back for an unregistered class is worth reading again only once this has moved.
	static std::atomic<int32> GNumModulesStarted = 0;

	// Set by the boot's OnPostEngineInit broadcast; a module started after it has missed its handlers.
	static bool GBootPostEngineInitDone = false;

	// OnPostEngineInit handlers added by modules started after boot. Like boot's broadcast, they run once the outermost
	// StartModule has started everything it is going to.
	static TArray<TPair<FName, FSimpleMulticastDelegate>> GPendingPostEngineInit;
	static int32 GStartModuleDepth = 0;

	struct FModuleStarting
	{
		FName Module;
		// Its library is loading and its objects aren't processed yet: it isn't loaded, but hasn't failed either
		bool bLibraryLoading = false;
	};

	// Modules being loaded, innermost last, from the module manager's notifications either side of it.
	static TArray<FModuleStarting> GModulesStarting;

	// Handlers waiting for the engine's object references, by the module they were queued for.
	static TArray<TPair<FName, FSimpleMulticastDelegate>> GDeferredPostEngineInit;

	// Handlers such as MetaSound's check for the asset manager, which only the rendering bring-up creates, so until then
	// they wait.
	static void RunPendingPostEngineInit()
	{
		// A handler can start a module, which would add to the array
		TArray<TPair<FName, FSimpleMulticastDelegate>> Pending = MoveTemp(GPendingPostEngineInit);
		for (TPair<FName, FSimpleMulticastDelegate>& Entry : Pending)
		{
			if (UAssetManager::IsInitialized())
			{
				Entry.Value.Broadcast();
			}
			else
			{
				UE_LOGF(LogFuel, Log, "OnPostEngineInit for module '%ls' deferred to rendering bring-up", *Entry.Key.ToString());
				GDeferredPostEngineInit.Add(MoveTemp(Entry));
			}
		}
	}

	// Bindings of a module whose DLL is gone: never called, and never destroyed either, since their destructors are that
	// module's code. Moving a delegate only moves its invocation list, which runs none of it.
	static void AbandonPostEngineInitBindings(FSimpleMulticastDelegate&& Bindings)
	{
		static TArray<FSimpleMulticastDelegate>* Abandoned = new TArray<FSimpleMulticastDelegate>();
		Abandoned->Add(MoveTemp(Bindings));
	}

	// The queues hold bindings moved off the delegate, where an unloading module's ShutdownModule can no longer remove them.
	// The module manager reports the unload after freeing the DLL.
	static void DropQueuedPostEngineInitBindings(FName UnloadedModule)
	{
		int32 NumDropped = 0;
		auto Drop = [UnloadedModule, &NumDropped](TPair<FName, FSimpleMulticastDelegate>& Entry)
		{
			if (Entry.Key != UnloadedModule)
			{
				return false;
			}
			AbandonPostEngineInitBindings(MoveTemp(Entry.Value));
			++NumDropped;
			return true;
		};
		GPendingPostEngineInit.RemoveAll(Drop);
		GDeferredPostEngineInit.RemoveAll(Drop);
		if (NumDropped > 0)
		{
			UE_LOGF(LogFuel, Log, "Dropped %d queued OnPostEngineInit batches as module '%ls' unloaded", NumDropped, *UnloadedModule.ToString());
		}
	}

	static void QueuePostEngineInitBindings(FName Owner)
	{
		FSimpleMulticastDelegate Bindings = MoveTemp(FCoreDelegates::GetOnPostEngineInit());
		if (Bindings.IsBound())
		{
			GPendingPostEngineInit.Emplace(Owner, MoveTemp(Bindings));
		}
	}

	// A load that fails after the first notification never sends the second, and leaves its module unloaded with its
	// library freed, so what was queued for it is that library's code.
	static void ForgetFailedModuleStarts()
	{
		while (!GModulesStarting.IsEmpty() && !GModulesStarting.Last().bLibraryLoading && !FModuleManager::Get().IsModuleLoaded(GModulesStarting.Last().Module))
		{
			DropQueuedPostEngineInitBindings(GModulesStarting.Pop().Module);
		}
	}

	// What is bound when a module's load starts belongs to the module whose startup is loading it
	static void BeginModuleStart(FName Module, bool bLibraryLoading)
	{
		ForgetFailedModuleStarts();
		QueuePostEngineInitBindings(GModulesStarting.IsEmpty() ? NAME_None : GModulesStarting.Last().Module);
		GModulesStarting.Push({ Module, bLibraryLoading });
	}

	// Python reports the native make/break functions it hasn't found once boot's last loading phase completes, which this
	// host doesn't run, and a module started later can bring structs that name more
	static void ReportUnresolvedMakeBreakFunctions()
	{
		IPythonScriptPlugin* Python = IPythonScriptPlugin::Get();
		if (Python && Python->IsPythonInitialized())
		{
			Python->ReportUnresolvedMakeBreakFunctions();
		}
	}

	static bool LoadModuleOnce(FName Module)
	{
		if (FModuleManager::Get().IsModuleLoaded(Module))
		{
			return true;
		}
		if (GFailedModules.Contains(Module))
		{
			return false;
		}

		// The bindings its startup adds are queued for it by the module manager notifications (StartModulesForPackageLoads)
		const bool bLoaded = FModuleManager::Get().LoadModule(Module) != nullptr;
		if (!bLoaded && GBootPostEngineInitDone)
		{
			// If it got as far as starting, what is bound since was bound by its code, whose library is now freed
			if (!GModulesStarting.IsEmpty() && GModulesStarting.Last().Module == Module)
			{
				AbandonPostEngineInitBindings(MoveTemp(FCoreDelegates::GetOnPostEngineInit()));
			}
			ForgetFailedModuleStarts();
		}

		if (!bLoaded)
		{
			GFailedModules.Add(Module);
		}
		return bLoaded;
	}

	// Plugins whose config files are loaded but not yet merged into the config branches (MergeOwnerPluginConfig).
	static TSet<FName> GPluginsWithUnmergedConfigs;

	void LoadPluginConfigs(const TSet<FName>* MountedPlugins)
	{
		check(IsInGameThread());
		for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetDiscoveredPlugins())
		{
			const FName PluginName(*Plugin->GetName());
			if (MountedPlugins && !MountedPlugins->Contains(PluginName))
			{
				continue;
			}
			const DynamicLayerPriority Priority = Plugin->GetType() == EPluginType::Engine ? DynamicLayerPriority::EnginePlugin : DynamicLayerPriority::ProjectPlugin;
			FConfigCacheIni::RegisterPlugin(PluginName, Plugin->GetBaseDir(), Plugin->GetExtensionBaseDirs(), Priority, /*bIncludePluginNameInBranchName*/ false);
			if (!FConfigCacheIni::DoesRegisteredPluginHaveConfigs(PluginName))
			{
				continue;
			}
			// The boot has loaded some plugin modules by now (Python, Interchange), and no later load merges for them.
			const bool bHasLoadedModule = Plugin->GetDescriptor().Modules.ContainsByPredicate([](const FModuleDescriptor& Module)
			{
				return FModuleManager::Get().IsModuleLoaded(Module.Name);
			});
			if (bHasLoadedModule)
			{
				FConfigCacheIni::AddPluginToAllBranches(PluginName);
			}
			else
			{
				GPluginsWithUnmergedConfigs.Add(PluginName);
			}

			FConfigContext ConfigContext = FConfigContext::ReadIntoGConfig();
			ConfigContext.ConfigFileTag = PluginName;
			FString Filename;
			if (ConfigContext.Load(*Plugin->GetName(), Filename))
			{
				FCoreRedirects::ReadRedirectsFromIni(Filename);
			}
		}
	}

	// The section FSystemSettings reads for the game or the editor, honouring its -SystemSettings= override.
	static FString GetSystemSettingsSectionName(bool bEditor)
	{
		const FString Prefix = TEXT("SystemSettings");
		FString OverrideName;
		if (FParse::Value(FCommandLine::Get(), TEXT("-SystemSettings="), OverrideName))
		{
			return OverrideName.StartsWith(Prefix) ? Prefix + OverrideName.RightChop(Prefix.Len()) : Prefix + OverrideName;
		}
		return bEditor ? TEXT("SystemSettingsEditor") : Prefix;
	}

	// True when setting Value at SetBy would leave Variable as it is. Set runs the change callbacks even then, and a
	// callback can copy the ini value over a setting edited since boot.
	static bool IsConsoleVariableAlreadySet(const IConsoleVariable& Variable, const TCHAR* Value, EConsoleVariableFlags SetBy)
	{
		const uint32 CurrentSetBy = (uint32)Variable.GetFlags() & ECVF_SetByMask;
		if (CurrentSetBy != (uint32)SetBy)
		{
			// A higher priority refuses the value; a lower one is raised by it
			return CurrentSetBy > (uint32)SetBy;
		}
		if (Variable.IsVariableFloat())
		{
			return Variable.GetFloat() == FCString::Atof(Value);
		}
		if (Variable.IsVariableInt() || Variable.IsVariableBool())
		{
			return Variable.GetInt() == FCString::Atoi(Value);
		}
		return Variable.GetString() == Value;
	}

	// Sets a console variable from an ini value as boot does. A value for a console variable nobody has registered yet
	// is held by a placeholder; a second placeholder for the same name takes the first one's value when it replaces it,
	// so the new value is set again on the placeholder that is returned.
	static void SetConsoleVariableFromIni(const FString& Ini, const TCHAR* Key, const FString& Value, EConsoleVariableFlags SetBy)
	{
		const TCHAR* const IniValue = UE::ConfigUtilities::ConvertValueFromHumanFriendlyValue(*Value);
		if (IConsoleObject* Object = IConsoleManager::Get().FindConsoleObject(Key, /*bTrackFrequentCalls*/ false))
		{
			const IConsoleVariable* Variable = Object->AsVariable();
			if (Variable && IsConsoleVariableAlreadySet(*Variable, IniValue, SetBy))
			{
				return;
			}
			UE::ConfigUtilities::OnSetCVarFromIniEntry(*Ini, Key, IniValue, SetBy);
		}
		else if (IConsoleVariable* HeldValue = IConsoleManager::Get().RegisterConsoleVariable(Key, IniValue, TEXT("IAmNoRealVariable"),
			(uint32)ECVF_Unregistered | (uint32)ECVF_CreatedFromIni | (uint32)SetBy))
		{
			HeldValue->Set(IniValue, SetBy);
		}
	}

	// Boot reads these sections into console variables once, after the plugins it mounts have merged their configs
	// (FuelStartup: ApplyRenderingSettings, then LoadConsoleVariablesFromINI). A plugin merged later gets them read again
	// here, in boot's order and at its priorities, from the first one the merge changed onwards, so that a later section
	// still wins where it did at boot. A console variable its module registers afterwards picks the value up then.
	// Settings that are cached when rendering starts keep their cached values, as for any later change to them.
	static void ApplyStartupConsoleVariables(const FConfigModificationTracker& ChangeTracker)
	{
		struct FStartupSection
		{
			FString Section;
			const FString* Ini;
			EConsoleVariableFlags SetBy;
			// FSystemSettings reads a BasedOn section first, and the key itself is not a console variable.
			bool bFollowBasedOn;
		};
		const FStartupSection StartupSections[] =
		{
			{ GetSystemSettingsSectionName(false), &GEngineIni, ECVF_SetBySystemSettingsIni, true },
			{ GetSystemSettingsSectionName(true), &GEngineIni, ECVF_SetBySystemSettingsIni, true },
			{ TEXT("/Script/Engine.RendererSettings"), &GEngineIni, ECVF_SetByProjectSetting, false },
			{ TEXT("/Script/Engine.RendererOverrideSettings"), &GEngineIni, ECVF_SetByProjectSetting, false },
			{ TEXT("ConsoleVariables"), &GEngineIni, ECVF_SetBySystemSettingsIni, false },
			{ TEXT("ConsoleVariables"), &GEditorIni, ECVF_SetBySystemSettingsIni, false },
		};

		bool bReplaying = false;
		for (const FStartupSection& StartupSection : StartupSections)
		{
			// Parents first, as FSystemSettingsData::LoadFromIni reads them
			TArray<FString, TInlineAllocator<4>> SectionChain;
			FString Section = StartupSection.Section;
			while (!Section.IsEmpty() && !SectionChain.Contains(Section))
			{
				SectionChain.Insert(Section, 0);
				FString BasedOn;
				if (!StartupSection.bFollowBasedOn || !GConfig->GetString(*Section, TEXT("BasedOn"), BasedOn, *StartupSection.Ini))
				{
					break;
				}
				Section = MoveTemp(BasedOn);
			}

			if (!bReplaying)
			{
				const TSet<FString>* ModifiedSections = ChangeTracker.ModifiedSectionsPerBranch.Find(FName(**StartupSection.Ini));
				bReplaying = ModifiedSections && SectionChain.ContainsByPredicate([ModifiedSections](const FString& ChainSection)
				{
					return ModifiedSections->Contains(ChainSection);
				});
			}
			if (!bReplaying)
			{
				continue;
			}
			for (const FString& ChainSection : SectionChain)
			{
				GConfig->ForEachValueInSection(*ChainSection, *StartupSection.Ini, [&StartupSection](FName Key, const FString& Value)
				{
					if (StartupSection.bFollowBasedOn && Key == TEXT("BasedOn"))
					{
						return;
					}
					TStringBuilder<128> KeyString;
					Key.ToString(KeyString);
					SetConsoleVariableFromIni(*StartupSection.Ini, *KeyString, Value, StartupSection.SetBy);
				});
			}
		}
		if (bReplaying)
		{
			IConsoleManager::Get().CallAllConsoleVariableSinks();
		}
	}

	// Merge the config files of the plugin that owns a module into the config branches, as boot does when it mounts an
	// enabled plugin (FPluginManager::ProcessEnabledPlugins), which the curated boot skips. The module's classes read
	// them when their defaults are made (ShellMesh binds its material expressions to shader code in the plugin's
	// MaterialExpressions.ini), so this precedes the module, whoever loads it.
	static void MergeOwnerPluginConfig(FName Module)
	{
		if (GPluginsWithUnmergedConfigs.IsEmpty())
		{
			return;
		}
		check(IsInGameThread());
		const TSharedPtr<IPlugin> OwnerPlugin = IPluginManager::Get().GetModuleOwnerPlugin(Module);
		if (!OwnerPlugin)
		{
			return;
		}
		const FName PluginName(*OwnerPlugin->GetName());
		if (GPluginsWithUnmergedConfigs.Remove(PluginName) == 0)
		{
			return;
		}
		FConfigModificationTracker ChangeTracker;
		FConfigCacheIni::AddPluginToAllBranches(PluginName, &ChangeTracker);
		ApplyStartupConsoleVariables(ChangeTracker);
	}

	// Plugin's runtime and uncooked-only modules that boot would start in this configuration, in the order boot starts
	// them within the plugin: a phase at a time, and within a phase as the plugin lists them. Plugins don't list their
	// modules in phase order (Niagara lists its PreDefault modules ahead of its PostConfigInit ones). A None loading phase
	// opts out of automatic loading; StartModule still loads such a module when it is the one asked for.
	static TArray<const FModuleDescriptor*> GetBootModules(const IPlugin& Plugin)
	{
		TArray<const FModuleDescriptor*> Modules;
		for (const FModuleDescriptor& Candidate : Plugin.GetDescriptor().Modules)
		{
			const bool bStartedWithPlugin = Candidate.Type == EHostType::Runtime || Candidate.Type == EHostType::RuntimeNoCommandlet
				|| Candidate.Type == EHostType::RuntimeAndProgram || Candidate.Type == EHostType::UncookedOnly;
			if (bStartedWithPlugin && Candidate.LoadingPhase != ELoadingPhase::None && Candidate.IsLoadedInCurrentConfiguration())
			{
				Modules.Add(&Candidate);
			}
		}
		Algo::StableSortBy(Modules, &FModuleDescriptor::LoadingPhase);
		return Modules;
	}

	// Start the runtime and uncooked-only modules of a plugin, in loading phase order, as boot would have: an uncooked-only
	// module's classes come with its runtime module's (UAFUncookedOnly started alone crashed at shutdown), and a runtime
	// module's subsystems expect its startup to have run.
	static void LoadPluginModules(const IPlugin& Plugin)
	{
		for (const FModuleDescriptor* Module : GetBootModules(Plugin))
		{
			LoadModuleOnce(Module->Name);
		}
	}

	// Start the modules of the plugins Plugin depends on, recursively, as boot would have before Plugin's own modules:
	// code commonly assumes them up (UGameFeaturesSubsystem::Get() dereferences an engine subsystem that only exists
	// once the GameFeatures module has started). Editor-type modules are left alone: they tend to assume a full editor
	// (RewindDebugger's startup requires LevelEditor already loaded).
	static void LoadPluginDependencyModules(const IPlugin& Plugin, TSet<FString>& Visited)
	{
		for (const FPluginReferenceDescriptor& Dependency : Plugin.GetDescriptor().Plugins)
		{
			// A disabled reference mustn't mark the plugin visited: another plugin may depend on it enabled
			if (!Dependency.bEnabled)
			{
				continue;
			}
			bool bAlreadyVisited = false;
			Visited.Add(Dependency.Name, &bAlreadyVisited);
			if (bAlreadyVisited)
			{
				continue;
			}
			if (TSharedPtr<IPlugin> DependencyPlugin = IPluginManager::Get().FindPlugin(Dependency.Name))
			{
				LoadPluginDependencyModules(*DependencyPlugin, Visited);
				LoadPluginModules(*DependencyPlugin);
			}
		}
	}

	// Editor modules are fair game here, unlike in LoadPluginDependencyModules: this is the module something asked for,
	// and modules that assume a full editor get fixed as they turn up.
	bool StartModule(FName Module, FStringView Reason)
	{
		check(IsInGameThread());

		if (FModuleManager::Get().IsModuleLoaded(Module))
		{
			return true;
		}
		if (GFailedModules.Contains(Module))
		{
			return false;
		}

		++GStartModuleDepth;
		ON_SCOPE_EXIT
		{
			if (--GStartModuleDepth == 0)
			{
				RunPendingPostEngineInit();
				ReportUnresolvedMakeBreakFunctions();
				UE::Fuel::PythonSupport::RunReadyStartupScripts();
			}
		};

		TArray<FName> LaterOwnerModules;
		if (TSharedPtr<IPlugin> OwnerPlugin = IPluginManager::Get().GetModuleOwnerPlugin(Module))
		{
			const FModuleDescriptor* Descriptor = OwnerPlugin->GetDescriptor().Modules.FindByPredicate([Module](const FModuleDescriptor& Candidate) { return Candidate.Name == Module; });
			if (Descriptor && !Descriptor->IsLoadedInCurrentConfiguration())
			{
				return false;
			}
			TSet<FString> Visited = { OwnerPlugin->GetName() };
			LoadPluginDependencyModules(*OwnerPlugin, Visited);

			// The plugin's own runtime and uncooked-only modules start around Module in the order boot starts them within
			// the plugin, since a module commonly assumes the ones before it have started (NiagaraEditor registers
			// Niagara types that only exist once Niagara has started), and an uncooked-only module's classes come with
			// its runtime module's (UAFUncookedOnly started alone crashed at shutdown). Those after it start whether or
			// not it does. Descriptors share one array, so pointer order is listing order.
			for (const FModuleDescriptor* OwnerModule : GetBootModules(*OwnerPlugin))
			{
				if (OwnerModule == Descriptor)
				{
					continue;
				}
				const bool bStartsBefore = !Descriptor
					|| OwnerModule->LoadingPhase < Descriptor->LoadingPhase
					|| (OwnerModule->LoadingPhase == Descriptor->LoadingPhase && OwnerModule < Descriptor);
				if (bStartsBefore)
				{
					LoadModuleOnce(OwnerModule->Name);
				}
				else
				{
					LaterOwnerModules.Add(OwnerModule->Name);
				}
			}
		}

		const bool bLoaded = LoadModuleOnce(Module);
		for (const FName OwnerModule : LaterOwnerModules)
		{
			LoadModuleOnce(OwnerModule);
		}
		if (bLoaded)
		{
			UE_LOGF(LogFuel, Display, "Loaded module '%ls' for %.*ls", *Module.ToString(), Reason.Len(), Reason.GetData());
			return true;
		}
		UE_LOGF(LogFuel, Warning, "Failed to load module '%ls' for %.*ls; not retrying it", *Module.ToString(), Reason.Len(), Reason.GetData());
		return false;
	}

	// Packages whose imports have been looked at. A package's imports only change when it is saved again, and saving
	// in this host only adds imports of modules that are already running. Like the rest of the import walk's state,
	// game thread only, with no lock: StartModulesForPackage leaves it alone off the game thread, as modules can only
	// start there, and the shutdown cleanup empties it there.
	static TSet<FName> GCheckedPackages;

	// The registry holds back the dependencies of an asset whose class isn't registered, so a package of a class from a
	// module that hasn't started reads as having none. Such a package isn't left checked after its first read: its header
	// is read again once a module has started, by this walk or the next one that reaches it, and after that only while a
	// read names a module to start for a missing class (see StartModulesForPackage). The value is GNumModulesStarted when
	// the package was read: until a module starts, reading it again would find the same, though the registry may have
	// released the dependencies on a tick of its own.
	static TMap<FName, int32> GPackagesToReread;

	// Starting a module can load packages of its own. Their imports are that module's business: its build dependencies
	// are already loaded, and walking from there would start modules inside another module's startup. The import hook
	// covers them.
	static bool GInWalk = false;

	// Whether the registry may be holding back Package's dependencies: none of its assets are recorded yet, or one's
	// class isn't registered. Adds the packages of such classes, the one import the walk can still learn of. A renamed
	// class is looked for under its new name, as the registry does, or the package would be read again for nothing.
	static bool MayHaveWithheldDependencies(const IAssetRegistry& AssetRegistry, FName Package, TArray<FName>& OutClassPackages)
	{
		TArray<FAssetData> Assets;
		AssetRegistry.GetAssetsByPackageName(Package, Assets, /*bIncludeOnlyOnDiskAssets*/ true, /*bSkipARFilteredAssets*/ false);
		bool bMayHaveWithheld = Assets.IsEmpty();
		for (const FAssetData& Asset : Assets)
		{
			if (Asset.AssetClassPath.IsNull())
			{
				continue;
			}
			FTopLevelAssetPath ClassPath = Asset.AssetClassPath;
			const FCoreRedirectObjectName RedirectedClass = FCoreRedirects::GetRedirectedName(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(ClassPath));
			if (RedirectedClass.IsValid())
			{
				ClassPath = FTopLevelAssetPath(RedirectedClass.ToString());
			}
			if (!FindObject<UClass>(ClassPath))
			{
				OutClassPackages.Add(ClassPath.GetPackageName());
				bMayHaveWithheld = true;
			}
		}
		return bMayHaveWithheld;
	}

	static void StartModulesForPackage(FStringView PackageNameView)
	{
		// Async loads can be requested from any thread. A load requested off the game thread isn't walked: by the time
		// the game thread could start its modules, the load is already under way. The import hook starts them for the
		// imports that resolve on the game thread.
		if (!IsInGameThread())
		{
			UE_LOGF(LogFuel, Verbose, "Not checking the imports of %.*ls: its load was requested off the game thread", PackageNameView.Len(), PackageNameView.GetData());
			return;
		}

		if (GInWalk)
		{
			return;
		}

		// Scripts released by an earlier walk and not run yet: this load may be one of them loading content that
		// needs another, already walked, so it is checked and walks nothing
		UE::Fuel::PythonSupport::RunStartupScriptsForImports();

		// StartModule can also be entered from Python or the import hook, outside a walk
		if (GStartModuleDepth > 0)
		{
			return;
		}

		const FName RootPackage(PackageNameView);
		if (GCheckedPackages.Contains(RootPackage) || FPackageName::IsScriptPackage(PackageNameView) || FPackageName::IsMemoryPackage(PackageNameView))
		{
			return;
		}

		IAssetRegistry* AssetRegistry = IAssetRegistry::Get();
		if (!AssetRegistry)
		{
			return;
		}

		// Run once the walk is over: a script can load content, and that content's walk releases the scripts it needs
		ON_SCOPE_EXIT
		{
			UE::Fuel::PythonSupport::RunStartupScriptsForImports();
		};
		TGuardValue<bool> WalkGuard(GInWalk, true);

		const double StartTime = FPlatformTime::Seconds();
		int32 NumPackages = 0;
		int32 NumHeaderReads = 0;
		int32 NumRereads = 0;
		TArray<FName> Pending = { RootPackage };
		TArray<FName> ScriptPackages;
		TArray<FName> Dependencies;
		TArray<FName> PackagesWithWithheldDependencies;
		TArray<FName> PackagesSkippedUntilModulesStart;
		TStringBuilder<256> Reason;
		Reason << TEXT("asset ") << PackageNameView;
		for (;;)
		{
			const int32 NumModulesStartedBeforePass = GNumModulesStarted;
			while (!Pending.IsEmpty())
			{
				const FName Package = Pending.Pop(EAllowShrinking::No);

				// Its dependencies were held back, and no module has started since to register the class they were held
				// back for. It is read again once one has, in a later pass of this walk if this pass starts one; if the
				// registry has released them on a tick of its own, it is walked as usual
				const int32* NumModulesStartedWhenRead = GPackagesToReread.Find(Package);
				if (NumModulesStartedWhenRead && *NumModulesStartedWhenRead == GNumModulesStarted)
				{
					Dependencies.Reset();
					AssetRegistry->GetDependencies(Package, Dependencies, UE::AssetRegistry::EDependencyCategory::Package, UE::AssetRegistry::EDependencyQuery::Hard);
					if (Dependencies.IsEmpty())
					{
						PackagesSkippedUntilModulesStart.Add(Package);
						continue;
					}
					GPackagesToReread.Remove(Package);
					NumModulesStartedWhenRead = nullptr;
				}

				bool bAlreadyChecked = false;
				GCheckedPackages.Add(Package, &bAlreadyChecked);
				if (bAlreadyChecked)
				{
					continue;
				}

				const bool bReread = NumModulesStartedWhenRead != nullptr;
				if (bReread)
				{
					GPackagesToReread.Remove(Package);
					++NumRereads;
				}
				else
				{
					++NumPackages;
				}
				FNameBuilder PackageName(Package);
				if (FPackageName::IsScriptPackage(PackageName.ToView()))
				{
					ScriptPackages.Add(Package);
					continue;
				}
				// Python types a held-back plugin start-up script defines: run the script before the package that imports them loads
				if (UE::Fuel::PythonSupport::ReleaseStartupScriptForPackage(PackageName.ToView()))
				{
					continue;
				}

				// A package already in memory resolved its imports when it loaded
				if (FPackageName::IsMemoryPackage(PackageName.ToView()) || FindObjectFast<UPackage>(nullptr, Package))
				{
					continue;
				}

				// Only a gathered package has its imports recorded; one the registry has only seen as another package's
				// dependency, or not at all, has its header read now. The re-read is forced: the gatherer skips a file it
				// has already read, and the registry only retries held back dependencies on a later tick
				if (bReread || !AssetRegistry->GetAssetPackageDataCopy(Package).IsSet())
				{
					FString Filename;
					if (!FPackageName::DoesPackageExist(PackageName.ToString(), &Filename))
					{
						continue;
					}
					AssetRegistry->ScanFilesSynchronous({ Filename }, /*bForceRescan*/ bReread);
					++NumHeaderReads;
				}

				Dependencies.Reset();
				AssetRegistry->GetDependencies(Package, Dependencies, UE::AssetRegistry::EDependencyCategory::Package, UE::AssetRegistry::EDependencyQuery::Hard);
				// After a re-read, read again only for a /Script package of a missing class that no walk has checked: checking
				// it starts the module that may register the class, and each is checked once. Otherwise the class may never
				// register (its module isn't built, or the class is gone), and the import hook still starts the modules the
				// package imports as it loads. MayHaveWithheldDependencies runs on a re-read too, for those packages
				if (Dependencies.IsEmpty() && MayHaveWithheldDependencies(*AssetRegistry, Package, Dependencies))
				{
					const bool bNamesModuleToStart = Algo::AnyOf(Dependencies, [](FName ClassPackage)
					{
						return !GCheckedPackages.Contains(ClassPackage) && FPackageName::IsScriptPackage(FNameBuilder(ClassPackage).ToView());
					});
					if (!bReread || bNamesModuleToStart)
					{
						PackagesWithWithheldDependencies.Add(Package);
					}
				}
				Pending.Append(Dependencies);
			}

			// A present /Script package doesn't mean its module has started: a monolithic build registers the classes of
			// every module a loaded one links against (or of every linked module, with -NoDelayedTypes), and a modular
			// build those of a library loaded only as another module's import. The module's own state is what counts
			for (const FName ScriptPackage : ScriptPackages)
			{
				const FName Module = FPackageName::GetShortFName(ScriptPackage);
				if (!FModuleManager::Get().IsModuleLoaded(Module) && FModuleManager::Get().ModuleExists(*Module.ToString()))
				{
					StartModule(Module, Reason.ToView());
				}
			}
			ScriptPackages.Reset();

			for (const FName Package : PackagesWithWithheldDependencies)
			{
				GCheckedPackages.Remove(Package);
				GPackagesToReread.Add(Package, NumModulesStartedBeforePass);
			}
			if (GNumModulesStarted == NumModulesStartedBeforePass)
			{
				break;
			}
			Pending = MoveTemp(PackagesWithWithheldDependencies);
			Pending.Append(PackagesSkippedUntilModulesStart);
			PackagesWithWithheldDependencies.Reset();
			PackagesSkippedUntilModulesStart.Reset();
			if (Pending.IsEmpty())
			{
				break;
			}
		}

		UE_CLOGF(NumPackages + NumRereads > 0, LogFuel, Verbose, "Checked the imports of %d packages for %.*ls (%d headers read, %d packages read again) in %.2fms",
			NumPackages, PackageNameView.Len(), PackageNameView.GetData(), NumHeaderReads, NumRereads, (FPlatformTime::Seconds() - StartTime) * 1000.0);
	}

	void StartModulesForPackageLoads()
	{
		const FDelegateHandle SyncHandle = FCoreDelegates::OnSyncLoadPackage.AddLambda([](const FString& PackageName)
		{
			StartModulesForPackage(PackageName);
		});
		const FDelegateHandle AsyncHandle = FCoreDelegates::GetOnAsyncLoadPackage().AddLambda([](FStringView PackageName)
		{
			StartModulesForPackage(PackageName);
		});
		// The walk misses packages queued off the game thread or loaded by a module's startup. Those of their imports the
		// loader resolves on the game thread name the module.
		const FDelegateHandle ImportHandle = FCoreUObjectDelegates::OnImportScriptPackage.AddLambda([](FName ScriptPackage)
		{
			const FName Module = FPackageName::GetShortFName(ScriptPackage);
			if (!FModuleManager::Get().IsModuleLoaded(Module) && FModuleManager::Get().ModuleExists(*Module.ToString()))
			{
				TStringBuilder<256> Reason;
				Reason << TEXT("an import of ") << ScriptPackage;
				StartModule(Module, Reason.ToView());
			}
		});
		const FDelegateHandle PostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddLambda([]()
		{
			GBootPostEngineInitDone = true;
		});
		if (IPythonScriptPlugin* Python = IPythonScriptPlugin::Get())
		{
			Python->RegisterOnPythonInitialized(FSimpleDelegate::CreateStatic(&ReportUnresolvedMakeBreakFunctions));
		}
		// The boot's broadcast left OnPostEngineInit empty, so what it holds after that was bound since. Each module's load
		// is bracketed by these notifications (any load, StartModule's or not, nested or not): what is bound when one starts
		// belongs to the module whose startup is loading it, and what is bound when it has started is its own. A module
		// library's load starts before its static initializers run; a statically linked module's, just before its startup.
		const FDelegateHandle LibraryLoadStartingHandle = FCoreDelegates::GetOnModuleLibraryLoadStarting().AddLambda([](FName Module)
		{
			MergeOwnerPluginConfig(Module);
			if (GBootPostEngineInitDone)
			{
				BeginModuleStart(Module, true);
			}
		});
		// Sent after the library's static initializers, whether or not it loaded. Queuing what they bound now keeps it
		// apart from what the loading module binds after a failure.
		const FDelegateHandle LibraryObjectsProcessedHandle = FCoreDelegates::GetOnModuleLibraryObjectsProcessed().AddLambda([](FName Module)
		{
			ForgetFailedModuleStarts();
			if (!GModulesStarting.IsEmpty() && GModulesStarting.Last().bLibraryLoading && GModulesStarting.Last().Module == Module)
			{
				QueuePostEngineInitBindings(Module);
				GModulesStarting.Last().bLibraryLoading = false;
			}
		});
		const FDelegateHandle ModuleStartingHandle = FModuleManager::Get().OnProcessLoadedObjectsCallback().AddLambda([](FName Module, bool)
		{
			// A library that came in as a link dependency sends no library notification when its module starts.
			MergeOwnerPluginConfig(Module);
			const bool bLibraryStarted = !GModulesStarting.IsEmpty() && GModulesStarting.Last().Module == Module;
			if (GBootPostEngineInitDone && !Module.IsNone() && !bLibraryStarted)
			{
				BeginModuleStart(Module, false);
			}
		});
		const FDelegateHandle ModulesChangedHandle = FModuleManager::Get().OnModulesChanged().AddLambda([](FName Module, EModuleChangeReason Reason)
		{
			if (Reason == EModuleChangeReason::ModuleLoaded)
			{
				++GNumModulesStarted;
			}

			if (Reason == EModuleChangeReason::ModuleUnloaded)
			{
				DropQueuedPostEngineInitBindings(Module);
			}
			else if (Reason == EModuleChangeReason::ModuleLoaded && !GModulesStarting.IsEmpty())
			{
				ForgetFailedModuleStarts();
				if (GModulesStarting.IsEmpty() || GModulesStarting.Last().Module != Module)
				{
					return;
				}
				QueuePostEngineInitBindings(Module);
				GModulesStarting.Pop();
				// A module loaded outside StartModule (Python's load_module, a direct LoadModule) has its handlers run now, as boot would
				if (GModulesStarting.IsEmpty() && GStartModuleDepth == 0)
				{
					RunPendingPostEngineInit();
				}
			}
		});
		AddShutdownCleanup(TEXT("package load module start"), [SyncHandle, AsyncHandle, ImportHandle, PostEngineInitHandle, LibraryLoadStartingHandle, LibraryObjectsProcessedHandle, ModuleStartingHandle, ModulesChangedHandle]()
		{
			FCoreDelegates::GetOnModuleLibraryLoadStarting().Remove(LibraryLoadStartingHandle);
			FCoreDelegates::GetOnModuleLibraryObjectsProcessed().Remove(LibraryObjectsProcessedHandle);
			FModuleManager::Get().OnProcessLoadedObjectsCallback().Remove(ModuleStartingHandle);
			FModuleManager::Get().OnModulesChanged().Remove(ModulesChangedHandle);
			FCoreDelegates::OnSyncLoadPackage.Remove(SyncHandle);
			FCoreDelegates::GetOnAsyncLoadPackage().Remove(AsyncHandle);
			FCoreUObjectDelegates::OnImportScriptPackage.Remove(ImportHandle);
			FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
			GCheckedPackages.Empty();
			GPackagesToReread.Empty();
			GPluginsWithUnmergedConfigs.Empty();
			GPendingPostEngineInit.Empty();
			GDeferredPostEngineInit.Empty();
		});
	}

	void BroadcastDeferredPostEngineInit()
	{
		// A handler can start a module, which would add to the array
		TArray<TPair<FName, FSimpleMulticastDelegate>> Deferred = MoveTemp(GDeferredPostEngineInit);
		for (TPair<FName, FSimpleMulticastDelegate>& Entry : Deferred)
		{
			Entry.Value.Broadcast();
		}
	}
}
