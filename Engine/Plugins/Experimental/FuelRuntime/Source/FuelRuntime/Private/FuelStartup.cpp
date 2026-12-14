// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// FFuel::Startup / Shutdown. Moved out of the Fuel program so the whole
// FFuel lifecycle lives in one module (the FuelRuntime plugin), shared by the
// monolithic Fuel.exe and by UnrealEditor.exe -fuel.
//
// Startup takes a command line (rather than argc/argv) and a boot-mode enum. It guards its low-level
// engine bring-up on `Mode == EFuelBootMode::Standalone`: the monolithic program reaches here
// with nothing initialized and runs the whole thing, while UnrealEditor.exe -fuel passes
// EditorHost — it has already done the low-level prologue + plugin discovery in FuelBoot.cpp,
// so that block is skipped and only the editor/plugin tail runs.

#include "ClassUseModules.h"
#include "Fuel.h"
#include "FuelPrologue.h"
#include "FuelPythonSupport.h"
#include "FuelRendering.h"

#include "Animation/MorphTarget.h"
#include "Containers/Set.h"
#include "ContentStreaming.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "DerivedDataCache.h"
#include "Editor.h"
#include "Engine/World.h"
#include "ForeignContentMount.h"
#include "GameplayTagsManager.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformOutputDevices.h"
#include "HAL/PlatformProperties.h"
#include "Interfaces/IPluginManager.h"
#include "NativeClassIndex.h"
#include "OnDemandModules.h"
#include "ModuleDescriptor.h"
#include "PluginDescriptor.h"
#include "PluginReferenceDescriptor.h"
#include "InputCoreTypes.h"
#include "Internationalization/PackageLocalizationManager.h"
#include "Internationalization/TextLocalizationManagerGlobals.h"
#include "MeshCardBuild.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "Misc/CoreMisc.h"
#include "Misc/DelayedAutoRegister.h"
#include "Misc/EngineVersion.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/QueuedThreadPoolWrapper.h"
#include "Modules/CompiledInModuleDependencies.h"
#include "Modules/ModuleManager.h"
#include "RenderingThread.h"
#include "Serialization/BulkDataRegistry.h"
#include "IO/IoDispatcher.h"
#include "ISourceControlModule.h"
#include "ISourceControlProvider.h"
#include "IModelContextProtocolModule.h"
#include "MCP/FuelHostToolset.h"
#include "MCP/FuelMcpIntegration.h"
#include "MCP/FuelToolsetCatalog.h"
#include "FuelMinimalEngine.h"
#include "FuelNullEngineLoop.h"
#include "Serialization/DerivedData.h"
#include "ShaderCompilerCore.h"
#include "ShaderCore.h"
#include "Styling/StarshipCoreStyle.h"
#include "Subsystems/SubsystemCollection.h"
#include "Virtualization/VirtualizationSystem.h"
#include "UObject/CoreRedirects.h"
#include "UObject/Package.h"
#include "UObject/PackageResourceManager.h"
#include "UObject/UObjectBase.h"
#include "UObject/UObjectGlobals.h"

DEFINE_LOG_CATEGORY(LogFuel);

struct FTimingEntry { int32 Line; const TCHAR* Desc; double TimeMs; };

#define LOG_TIME(Desc) { StartupTimings.Add({ __LINE__, TEXT(Desc), (FPlatformTime::Seconds() - Start) * 1000.0 }); \
	UE_LOGF(LogFuel, Display, ":::::: [%ls] +%.1fms", TEXT(Desc), (FPlatformTime::Seconds() - Start) * 1000.0); \
	GLog->Flush(); }

// Systems brought up eagerly because nothing yet brings them up on demand. EVERY ENTRY HERE IS A
// DEFECT TO REMOVE, not a feature to extend.
//
// Two kinds live here. Lazy singletons whose first touch must not land on a worker thread, which the
// normal engine happens to touch first on the game thread during UEngine::Init or FEngineLoop::PreInit;
// and optional globals that FEngineLoop creates unconditionally and their users merely null-check. This
// cuts directly against where Fuel is going - initialise lazily, on demand - so treat growth
// of this function as a signal to go fix the system instead of adding a line to it.
//
// An entry can be deleted once either: the singleton becomes safe to construct concurrently, its call
// site stops using a game-thread-only accessor (IStreamingManager::Get_Concurrent already exists for
// precisely that and simply returns null rather than constructing), or the first code that needs the
// global creates it.
//
// Takes the caller's timing state because LOG_TIME expands to StartupTimings and Start by name, so
// those parameter names are load-bearing. Each singleton keeps its own phase so the boot budget can
// still attribute cost individually.
static void PrewarmGameThreadOnlySingletons(TArray<FTimingEntry>& StartupTimings, double Start)
{
	// PythonScriptPlugin's codegen imports default values under a ParallelFor, and the manager's
	// header-side lazy init is unguarded, so two workers can double-construct it.
	UGameplayTagsManager::Get();
	LOG_TIME("gameplaytags");

	// Serialising a UStaticMeshComponent on an async loading worker reaches NotifyIfStaticMeshChanged
	// (StaticMeshComponent.cpp, WITH_EDITOR only) -> IStreamingManager::Get(), a lazily created static
	// global whose constructor reads CVarSetTextureStreaming through GetValueOnGameThread(). Off the
	// game thread that trips ensure(GetShadowIndex() == 0) on every single map load. The normal engine
	// never sees it only because UEngine::Init logs the texture-streaming state first.
	IStreamingManager::Get();
	LOG_TIME("streaming manager");

	// Class default objects are created lazily here (SetPreCreateCompiledInClassDefaultObjects(false)), and two threads
	// creating one at once corrupt it. Async skeletal mesh builds get this one on their workers (FSkeletalMeshRenderData::Cache).
	// Remove once lazy creation is safe off the game thread (unreal-console-ect).
	GetDefault<UMorphTarget>();
	LOG_TIME("morph target default object");

	// Async build/import code reaches the DDC from worker threads, and first-time lazy creation of the cache
	// (UE::DerivedData::GetCache() in DerivedDataCacheModule.cpp) asserts on the game thread.
	UE::DerivedData::GetCache();
	LOG_TIME("derived data cache");

	// Uses the factory the Virtualization module registered when it loaded. Mirrors FEngineLoop's editor init
	// so backend/config errors surface at a defined point rather than lazily force-initializing mid
	// package-load. Backend connections (DDC + P4 SourceControlCache) stay lazy per
	// [Core.VirtualizationModule]:LazyInitConnections, so this does not require -p4 by itself.
	UE::Virtualization::Initialize(UE::Virtualization::EInitializationFlags::None);
	LOG_TIME("virtualization");

	// Needed for UStaticMesh::Build / UProceduralMeshComponent card generation. Most users null-check it, but
	// saving a static mesh's card representation data does not, so it has to exist before the first save.
	GCardRepresentationAsyncQueue = new FCardRepresentationAsyncQueue();
	LOG_TIME("card repr");

	// FEngineLoop::PreInit initializes this in the block that allocates GShaderCompilingManager, which
	// this boot skips. Without it the first shader path fixup inside InitializeShaderTypes fails
	// checkf(bInitialized) in FShaderHashCache::GetPlatformIncludeDirectory, so any later render
	// bring-up in this process would assert.
	if (AllowShaderCompiling())
	{
		InitializeShaderHashCache();
	}
	LOG_TIME("shader hash cache");
}

// Whether the virtualization backend graph in use stores payloads in revision control. That's the graph the
// virtualization manager picks: the command line's, else the config's, from the legacy section first.
// EnablePayloadVirtualization isn't consulted - it only gates pushing, and pulls happen regardless.
static bool VirtualizationUsesRevisionControl()
{
	FString GraphName;
	if (!FParse::Value(FCommandLine::Get(), TEXT("-VABackendGraph="), GraphName)
		&& !FParse::Value(FCommandLine::Get(), TEXT("-VA-BackendGraph="), GraphName)
		&& !GConfig->GetString(TEXT("Core.ContentVirtualization"), TEXT("BackendGraph"), GraphName, GEngineIni)
		&& !GConfig->GetString(TEXT("Core.VirtualizationModule"), TEXT("BackendGraph"), GraphName, GEngineIni))
	{
		return false;
	}
	bool bUsesRevisionControl = false;
	GConfig->ForEachValueInSection(*GraphName, GEngineIni, [&bUsesRevisionControl](FName Key, const FString& Value)
	{
		bUsesRevisionControl |= Value.Contains(TEXT("Type=P4SourceControl"));
	});
	return bUsesRevisionControl;
}

// -MountedPluginList=<file> names, one per line, the plugins a full boot of the project mounts; the content, config
// and redirects of every other plugin stay out. The curated boot runs none of the code that decides that (the plugin
// manager, or a game over its game feature plugins), so without the list an asset can resolve a reference that a
// full boot leaves unresolved. A module of a plugin that is left out still starts if a package imports its classes,
// without the plugin's config. Unset without the option.
// Ends the process with a failing exit code after an error that boot cannot continue from. A fatal error is not used
// for this: the process can then end with exit code 0, which the caller takes for success.
static void ExitOnBootError(const FString& Message)
{
	UE_LOGF(LogFuel, Error, "%ls", *Message);
	FPlatformMisc::RequestExitWithStatus(/*Force*/ true, 1);
}

static TOptional<TSet<FName>> ReadMountedPluginList()
{
	TOptional<TSet<FName>> MountedPlugins;
	FString ListPath;
	if (FParse::Value(FCommandLine::Get(), TEXT("-MountedPluginList="), ListPath))
	{
		TArray<FString> PluginNames;
		if (!FFileHelper::LoadFileToStringArray(PluginNames, *ListPath))
		{
			ExitOnBootError(FString::Printf(TEXT("Could not read the mounted plugin list '%s'."), *ListPath));
		}
		MountedPlugins.Emplace();
		for (FString& PluginName : PluginNames)
		{
			PluginName.TrimStartAndEndInline();
			if (!PluginName.IsEmpty())
			{
				MountedPlugins->Add(FName(*PluginName));
			}
		}
	}
	return MountedPlugins;
}


// Phase names are compile-time literals with no characters JSON would escape, so they are written
// verbatim. The boot mode is recorded because the editor host skips the standalone prologue, leaving the
// two modes with different phase sets that a consumer has to reconcile.
static void WriteStartupProfileJson(const TArray<FTimingEntry>& Timings, UE::Fuel::EFuelBootMode Mode)
{
	FString OutputPath;
	if (!FParse::Value(FCommandLine::Get(), TEXT("profilejson="), OutputPath))
	{
		return;
	}

	const FString PlatformName(FPlatformProperties::IniPlatformName());

	FString Json = TEXT("{\n");
	Json += FString::Printf(TEXT("\t\"bootMode\": \"%s\",\n"),
		Mode == UE::Fuel::EFuelBootMode::Standalone ? TEXT("standalone") : TEXT("editor"));
	Json += FString::Printf(TEXT("\t\"changelist\": %u,\n"), FEngineVersion::Current().GetChangelist());
	Json += FString::Printf(TEXT("\t\"platform\": \"%s\",\n"), *PlatformName);
	Json += FString::Printf(TEXT("\t\"configuration\": \"%s\",\n"), LexToString(FApp::GetBuildConfiguration()));
	Json += TEXT("\t\"phases\": [\n");

	double PreviousTimeMs = 0.0;
	for (int32 Index = 0; Index < Timings.Num(); ++Index)
	{
		const FTimingEntry& Entry = Timings[Index];
		Json += FString::Printf(TEXT("\t\t{ \"phase\": \"%s\", \"line\": %d, \"timeMs\": %.3f, \"deltaMs\": %.3f }%s\n"),
			Entry.Desc, Entry.Line, Entry.TimeMs, Entry.TimeMs - PreviousTimeMs,
			Index + 1 < Timings.Num() ? TEXT(",") : TEXT(""));
		PreviousTimeMs = Entry.TimeMs;
	}

	Json += TEXT("\t]\n}\n");

	if (!FFileHelper::SaveStringToFile(Json, *OutputPath))
	{
		UE_LOGF(LogFuel, Warning, "Failed to write startup profile to %ls", *OutputPath);
	}
}

void FFuel::Startup(const FString& InCmdLine, UE::Fuel::EFuelBootMode Mode)
{
	TArray<FTimingEntry> StartupTimings;
	double Start = FPlatformTime::Seconds();

	LOG_TIME("start");

	// Low-level engine bring-up. The standalone program runs it here; the editor fast-boot (EditorHost)
	// already ran it before loading this module, so we skip straight to the plugin mounts + tail.
	if (Mode == UE::Fuel::EFuelBootMode::Standalone)
	{
		// -nullrhi / -ddc / -pakdir augmentation + FCommandLine::Set now live in BringUpFuel below;
		// read projectdir= straight from InCmdLine (it's in the raw command line, and this runs before the
		// bring-up publishes FCommandLine).
		FString OverrideProjectDir;
		if (FParse::Value(*InCmdLine, TEXT("projectdir="), OverrideProjectDir, false))
		{
			OverrideProjectDir = OverrideProjectDir.Replace(TEXT("\\"), TEXT("/"));
			if (!OverrideProjectDir.EndsWith(TEXT("/")))
			{
				OverrideProjectDir += TEXT("/");
			}
			FPlatformMisc::SetOverrideProjectDir(OverrideProjectDir);
		}
		FApp::SetProjectName(TEXT("Fuel"));

		// Shared platform + low-level bring-up (message-box/output-device/pak setup through
		// CoreUObject/Projects/AssetRegistry) — see FuelPrologue.h. Standalone: the pak layer is
		// fatal (content lives only in the install pak) and the relocated binary remaps /Engine + /Game.
		// LOG_TIME expands to the local StartupTimings/Start so it can't cross the header; adapt it here.
		auto LogPhase = [&StartupTimings, Start](const TCHAR* Phase)
		{
			StartupTimings.Add({ 0, Phase, (FPlatformTime::Seconds() - Start) * 1000.0 });
			UE_LOGF(LogFuel, Display, ":::::: [%ls] +%.1fms", Phase, (FPlatformTime::Seconds() - Start) * 1000.0);
			GLog->Flush();
		};
		UE::Fuel::FPrologueParams PrologueParams{
			/*CommandLine*/ InCmdLine,
			/*OnPostCoreUObjectLoaded*/ []()
			{
				// /Engine + /Game foreign-content remap (program-side; the editor host doesn't need it).
				UE::ForeignContent::MaybeRemapEngineMountPoint();
				UE::ForeignContent::MaybeRemapGameMountPoint();
			}
		};
#if IS_MONOLITHIC && UE_WITH_DELAY_REGISTERED_MODULES
		// Most modules linked into this program never start. Register a module's types when it, or a module linking
		// against it, loads - as a modular build would - instead of all of them at startup. Before CoreUObject starts.
		// UnrealBuildTool compiles every module's link dependencies into the program (bSupportDelayedCompiledInTypes);
		// without them nothing is delayed. Nor is it without the native-class manifest, which finds the module behind a
		// delayed type that's asked for by name.
		if (!FParse::Param(*InCmdLine, TEXT("NoDelayedTypes")) && !FCompiledInModuleDependencies::GetAll().IsEmpty())
		{
			if (UE::Fuel::NativeClassIndex::EnableForDelayedCompiledInTypes())
			{
				TMap<FName, TArray<FName>> LinkedModuleDependencies;
				LinkedModuleDependencies.Reserve(FCompiledInModuleDependencies::GetAll().Num());
				for (const FCompiledInModuleDependencies& Module : FCompiledInModuleDependencies::GetAll())
				{
					TArray<FName>& Dependencies = LinkedModuleDependencies.Add(FName(Module.ModuleName));
					Dependencies.Reserve(Module.Dependencies.Num());
					for (const TCHAR* Dependency : Module.Dependencies)
					{
						Dependencies.Add(FName(Dependency));
					}
				}
				UE_LOGF(LogFuel, Log, "Delaying the compiled-in types of %d linked modules until they load", LinkedModuleDependencies.Num());
				SetDelayCompiledInTypesOfUnloadedModules(MoveTemp(LinkedModuleDependencies));
			}
			else
			{
				UE_LOGF(LogFuel, Warning, "Registering every compiled-in type at startup: the executable has no readable native-class manifest (.uclasses) beside it");
			}
		}
#endif
		UE::Fuel::BringUpFuel(UE::Fuel::EFuelBootMode::Standalone, PrologueParams, LogPhase);

		// Plugin discovery + content-mount registration (runs after AssetRegistry so its
		// OnContentPathMounted listener catches each new mount).
		{
			TArray<FString> ExtraPluginRoots;
			FString ProjectDirArg;
			if (FParse::Value(*InCmdLine, TEXT("projectdir="), ProjectDirArg, false))
			{
				const FString Plugins = FPaths::ConvertRelativePathToFull(FPaths::Combine(ProjectDirArg, TEXT("Plugins")));
				if (FPaths::DirectoryExists(Plugins))
				{
					ExtraPluginRoots.Add(Plugins);
				}
			}
			bool bAddedEnginePluginsRoot = false;
			FString EngineDirArg;
			if (FParse::Value(*InCmdLine, TEXT("enginedir="), EngineDirArg, false))
			{
				const FString Plugins = FPaths::ConvertRelativePathToFull(FPaths::Combine(EngineDirArg, TEXT("Plugins")));
				if (FPaths::DirectoryExists(Plugins))
				{
					ExtraPluginRoots.Add(Plugins);
					bAddedEnginePluginsRoot = true;
				}
			}
			if (!bAddedEnginePluginsRoot && !ProjectDirArg.IsEmpty())
			{
				FString Cur = FPaths::ConvertRelativePathToFull(ProjectDirArg);
				while (!Cur.IsEmpty())
				{
					const FString Candidate = FPaths::Combine(Cur, TEXT("Engine"), TEXT("Plugins"));
					if (FPaths::DirectoryExists(Candidate))
					{
						ExtraPluginRoots.Add(Candidate);
						break;
					}
					const FString Parent = FPaths::GetPath(Cur);
					if (Parent == Cur) { break; }
					Cur = Parent;
				}
			}

			for (const FString& Root : ExtraPluginRoots)
			{
				IPluginManager::Get().AddPluginSearchPath(Root, /*bRefresh*/false);
			}

			IPluginManager::Get().RefreshPluginsList();
		}
	}

	const TOptional<TSet<FName>> MountedPlugins = ReadMountedPluginList();

	// Plugins' redirects, which assets saved before a rename need whether or not the plugin's code ever starts. This boot
	// never registers plugins with the config system, so their files are looked for here.
	{
		TArray<FString> PluginDirs;
		for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetDiscoveredPlugins())
		{
			if (!MountedPlugins || MountedPlugins->Contains(FName(*Plugin->GetName())))
			{
				PluginDirs.Add(Plugin->GetBaseDir());
			}
		}
		FCoreRedirects::ReadRedirectsFromPluginDirs(PluginDirs);
	}
	LOG_TIME("plugin redirects");

	// Register content-dir mount points for every discovered content plugin (e.g. /Interchange), so
	// Interchange's pipeline assets (/Interchange/Pipelines/Default*) resolve. Runs for BOTH modes: the
	// Standalone branch above refreshed the plugin list; the editor host discovered plugins before handoff
	// and loaded AssetRegistry, so its OnContentPathMounted listener still catches each new mount. Stays
	// plugin-side (not in the shared header) because it uses the plugin's ForeignContent marker.
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetDiscoveredPlugins())
	{
		if (!Plugin->CanContainContent() || (MountedPlugins && !MountedPlugins->Contains(FName(*Plugin->GetName()))))
		{
			continue;
		}
		const FString ContentDir = Plugin->GetContentDir();
		if (!FPaths::DirectoryExists(ContentDir))
		{
			continue;
		}
		FPackageName::RegisterMountPoint(Plugin->GetMountedAssetPath(), ContentDir);
		UE::ForeignContent::MarkPluginMounted(
			Plugin->GetName(), FPaths::ConvertRelativePathToFull(ContentDir));
	}
	LOG_TIME("plugin mounts");

	// --- Editor / plugin tail (runs for both the program and the editor fast-boot) ---

	FModuleManager::Get().LoadModule(TEXT("UnrealEd"));
	LOG_TIME("unrealed");

	FModuleManager::Get().LoadModule(TEXT("Sockets"));
	FModuleManager::Get().LoadModule(TEXT("Networking"));
	FModuleManager::Get().LoadModule(TEXT("Engine"));
	// The material cook-time code an editor's Engine depends on; started with Engine, before any material is made
	FModuleManager::Get().LoadModule(TEXT("RenderCooker"));
	FModuleManager::Get().LoadModule(TEXT("AnimationDataController"));
	FModuleManager::Get().LoadModule(TEXT("PropertyAccessEditor"));
	// AudioEditor registers the SoundCue graph editor (USoundCue::SetSoundCueAudioEditor). Without it,
	// USoundCue::PostLoad's GIsEditor branch null-derefs GetSoundCueAudioEditor() when loading any asset
	// that references a SoundCue — common in gameplay actors dumped via DumpAsset.
	FModuleManager::Get().LoadModule(TEXT("AudioEditor"));
	// Registers the "Default" virtualization factory (static init in the Virtualization module) so a lazy
	// payload pull mounts FVirtualizationManager instead of FNullVirtualizationSystem. Without it, loading
	// any asset with a virtualized (>= MinPayloadLength) bulk payload — e.g. UEFN content — pulls 0 bytes
	// and crashes in PostLoad (UCurveLinearColorAtlas::UpdateTextures). Runs for both boot modes.
	FModuleManager::Get().LoadModule(TEXT("Virtualization"));
	LOG_TIME("engine modules");

	// The monolithic host registers every subsystem class it links, whether or not its module started, so without
	// this every world and editor collection would initialize subsystems against modules that never ran StartupModule.
	// They arrive when their module starts instead.
	FSubsystemCollectionBase::SetRequireLoadedModuleForAllSubsystems(true);

	// A project whose virtualized payloads live in revision control needs the Perforce provider available when a pull
	// first misses the caches. That connection is lazy (LazyInitConnections), but it is made on a pull worker thread,
	// where modules can't be loaded, and the backend refuses unless the plugin counts as enabled - which the curated
	// boot, skipping ConfigureEnabledPlugins, never marks. So for such a project, enable the plugin and start the two
	// modules here, without connecting. -p4 connects source control at boot below, which needs the same.
	const bool bConnectSourceControl = FParse::Param(FCommandLine::Get(), TEXT("p4"));
	if (bConnectSourceControl || VirtualizationUsesRevisionControl())
	{
		if (IPluginManager::Get().EnableSingleDiscoveredCodePlugin(TEXT("PerforceSourceControl")))
		{
			FModuleManager::Get().LoadModule(TEXT("SourceControl"));
			FModuleManager::Get().LoadModule(TEXT("PerforceSourceControl"));
		}
		else
		{
			UE_LOGF(LogFuel, Warning, "Could not enable the PerforceSourceControl plugin; virtualized payloads "
				"stored in revision control will not pull.");
		}
	}
	LOG_TIME("virtualization revision control");

	if (bConnectSourceControl)
	{
		FModuleManager::Get().LoadModule(TEXT("SourceControl"));
		FModuleManager::Get().LoadModule(TEXT("PerforceSourceControl"));
		ISourceControlModule::Get().SetProvider(FName(TEXT("Perforce")));
		const ISourceControlProvider::FInitResult InitResult =
			ISourceControlModule::Get().GetProvider().Init(ISourceControlProvider::EInitFlags::AttemptConnection);
		UE_LOGF(LogFuel, Display, "Source control: Perforce provider connection %ls",
			InitResult.bIsAvailable ? TEXT("established") : TEXT("FAILED (auto-checkout on save will not work)"));
	}
	LOG_TIME("source control");

	// FEngineLoop runs this phase from AppInit, which this boot never calls, so nothing registered for it
	// ran. The asset registry's gatherer preloader is registered here, and without it constructing the
	// gatherer - any path scan - asserts check(bInitialized). Its registrants want config, GIsEditor and the
	// project directories, all of which are set by now.
	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::IniSystemReady);
	// FEngineLoop runs this once the EarliestPossible plugin modules have loaded, which this boot starts on demand
	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::EarliestPossiblePluginsLoaded);
	LOG_TIME("ini system ready");

	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::PreObjectSystemReady);
	ProcessNewlyLoadedUObjects();
	// After the compiled-in classes are registered, so the material is made with the partials modules add to its classes;
	// made before that, it would have none constructed, yet have them destructed on exit. Before ObjectSystemReady,
	// whose registrants could otherwise be first to make a material and resolve the real default materials.
	UE::Fuel::InstallMockDefaultMaterial();
	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::ObjectSystemReady);
	LOG_TIME("uobject register");

	PrewarmGameThreadOnlySingletons(StartupTimings, Start);

	FModuleManager::Get().LoadModule(TEXT("PythonScriptPluginPreload"));
	FModuleManager::Get().LoadModule(TEXT("PythonScriptPlugin"));
	FModuleManager::Get().LoadModule(TEXT("InterchangeImport"));
	// The default Interchange pipeline assets (/Interchange/Pipelines/Default*) reference generic
	// pipeline classes (InterchangeGenericAssetsPipeline / *TexturePipeline / *MaterialPipeline, ...)
	// from /Script/InterchangePipelines. Without this module those classes don't exist, the pipeline
	// assets fail to load, and imports run with no pipeline ("nothing to import").
	FModuleManager::Get().LoadModule(TEXT("InterchangePipelines"));
	FModuleManager::Get().LoadModule(TEXT("TypedElementFramework"));
	LOG_TIME("python/elements");

	// Enable automatic newly-loaded-object processing NOW, before the MCP + toolset modules (and any late,
	// run-phase module) load below. It creates each C++ module's /Script package + UClasses BEFORE that
	// module's StartupModule runs. ModelContextProtocolEditor's StartupModule requires this: it calls
	// OverrideBPTypeForClass, which dereferences the class's package — with the gate off its own classes are
	// unconstructed and it access-violates in the editor -fuel path (the monolithic exe hides this,
	// since its classes register at static init). This also covers late loads like DumpAssetCommandlet
	// pulling in NiagaraEditor (whose StartupModule constructs a UScriptStruct needing /Script/NiagaraEditor).
	// Matches FEngineLoop::PreInit's final step; the manual ProcessNewlyLoadedUObjects() flushes below are
	// now redundant-but-harmless safety passes.
	FModuleManager::Get().StartProcessingNewlyLoadedObjects();
	LOG_TIME("start processing newly-loaded objects");

	// Optional because of its cost: over a second in a project with thousands of plugins.
	if (FParse::Param(FCommandLine::Get(), TEXT("PluginConfigs")))
	{
		UE::Fuel::OnDemandModules::LoadPluginConfigs(MountedPlugins.GetPtrOrNull());
		LOG_TIME("plugin configs");
	}

	// Loading a package starts the modules its classes come from, from here on; not before, for the reason above
	UE::Fuel::OnDemandModules::StartModulesForPackageLoads();

	// Python's unreal.<Name> and extension method misses can start modules from here on; not before, for the reason above
	UE::Fuel::PythonSupport::BindResolvers();

	const TCHAR* McpStartupCmdLine = FCommandLine::Get();
	if (FParse::Param(McpStartupCmdLine, TEXT("mcp")) && !FParse::Param(McpStartupCmdLine, TEXT("interactive")))
	{
		FModuleManager::Get().LoadModule(TEXT("HTTPServer"));
		// ToolsetRegistry only, not ToolsetRegistryEngine: its WorldContextObject resolver only returns game and PIE worlds,
		// which this host never has.
		FModuleManager::Get().LoadModule(TEXT("ToolsetRegistry"));
		FModuleManager::Get().LoadModule(TEXT("ModelContextProtocol"));
		FModuleManager::Get().LoadModule(TEXT("ModelContextProtocolEngine"));
		// ModelContextProtocolEditor owns the ToolsetRegistry->MCP bridge (the list_toolsets/
		// describe_toolset/call_tool meta-tools + the adapter manager). Its StartupModule hooks
		// OnRefreshTools and registers the meta-tools at OnPostEngineInit (which this boot broadcasts);
		// headless it simply skips the GEditor-subsystem re-register hook. Loading it here replaces
		// Fuel's former hand-rolled adapter — we only register our own toolset classes below.
		FModuleManager::Get().LoadModule(TEXT("ModelContextProtocolEditor"));

		// Toolset coverage is opt-in via the AllToolsets aggregator (EnabledByDefault=false): the standalone
		// Fuel.exe builds it in; the editor -fuel path only if a dev enabled it. Load each
		// aggregated toolset plugin's modules HERE — only in MCP mode — so plain REPL/commandlet/daemon
		// sessions never pay for ~25 editor modules. Walk AllToolsets' plugin list rather than hardcoding names.
		// Gate each load on ModuleExists (the module is built/known) rather than IPlugin::IsEnabled(): the
		// curated boot skips the normal plugin-enable configuration, so IsEnabled() is unreliable here. When
		// AllToolsets wasn't built into this binary, ModuleExists is false for its modules and we skip silently.
		// A toolset plugin the catalog covers registers stand-ins for its toolsets instead of loading
		UE::Fuel::ToolsetCatalog::Initialize();
		if (const TSharedPtr<IPlugin> AllToolsets = IPluginManager::Get().FindPlugin(TEXT("AllToolsets")); AllToolsets.IsValid())
		{
			int32 NumToolsetModules = 0;
			for (const FPluginReferenceDescriptor& ToolsetRef : AllToolsets->GetDescriptor().Plugins)
			{
				if (!ToolsetRef.bEnabled)
				{
					continue;
				}
				const TSharedPtr<IPlugin> ToolsetPlugin = IPluginManager::Get().FindPlugin(ToolsetRef.Name);
				if (!ToolsetPlugin.IsValid())
				{
					continue;
				}
				NumToolsetModules += UE::Fuel::ToolsetCatalog::LoadToolsetPlugin(*ToolsetPlugin);
			}
			UE_LOGF(LogFuel, Display, "Loaded %d toolset module(s) via AllToolsets", NumToolsetModules);
		}

		// Register Fuel's own toolset classes (and any AllToolsets class whose module didn't
		// self-register) into the ToolsetRegistry. The ModelContextProtocolEditor adapter loaded above
		// exposes whatever ends up in the registry over MCP — no Fuel-side adapter needed.
		UE::Fuel::MCP::RegisterToolsetClasses([](const UClass&) { return true; });
	}
	LOG_TIME("mcp setup");

	// Finalize UClass registration for every module loaded above (Python / Interchange / MCP / toolsets).
	// In a monolithic build these register at static-init before Startup; as runtime DLLs loaded during
	// the tail they need an explicit pass here, or later commandlet lookups (e.g. PythonScriptCommandlet
	// for RunPython / RunCommandlet) fail with "Commandlet class not found".
	ProcessNewlyLoadedUObjects();
	LOG_TIME("process loaded classes");

	GIsEditor = true;
	LOG_TIME("editor flags");

	// A full editor fills the input key tables when it creates its Slate application, which Fuel never does.
	// Blueprint input key nodes look them up while their Blueprint loads or is indexed for search.
	EKeys::Initialize();
	LOG_TIME("input keys");

	// Engine object, for the code that dereferences GEngine/GEditor unconditionally, and the place to hang
	// on-demand initialization off the engine's own entry points. It goes here because both paths that build
	// an engine - FEngineLoop::Init and HandleCommandletExecution - construct and initialize it before
	// broadcasting OnPostEngineInit. The loop has static storage duration because UEngine keeps a raw pointer
	// to it for as long as the engine lives.
	static FFuelNullEngineLoop NullEngineLoop;

	// Close the DisregardForGC window before the engine exists, as FEngineLoop does - it closes it in
	// PreInitPostStartupScreen, well before GEngine->Init. Everything created while the window is open
	// is rooted when it closes, and the editor world must not be: loading a map destroys the current
	// world, and CheckForWorldGCLeaks fails fatally if a collection cannot free it. Single-shot boots
	// need this too, because while the window is open CollectGarbage is a no-op and the same check
	// fails. RunConsole's later call for long-lived sessions then finds the window closed and returns.
	FlushAsyncLoading();
	UFuelHostToolset::EnableGarbageCollectionForLongLivedSession();

	// Both globals, GUnrealEd left null - the same assignment HandleCommandletExecution makes
	// for every -run= commandlet. GEditor is what the editor-side asserts actually test; the
	// level-instance editor module is one of them.
	UFuelMinimalEngine* MinimalEngine = NewObject<UFuelMinimalEngine>(GetTransientPackage());
	GEngine = MinimalEngine;
	GEditor = MinimalEngine;
	GEngine->Init(&NullEngineLoop);
	UE::Fuel::AddShutdownCleanup(TEXT("minimal engine"), []()
	{
		GEngine->PreExit();
	});
	LOG_TIME("minimal engine");

	UE::Fuel::ApplyRenderingSettings();
	// FEngineLoop::PreInit applies these after the rendering settings, so that they override them: ConsoleVariables.ini,
	// and the [ConsoleVariables] sections of the engine and editor ini files.
	FConfigCacheIni::LoadConsoleVariablesFromINI();
	LOG_TIME("rendering settings");

	MinimalEngine->BeginPostEngineInitBroadcast();
	FCoreDelegates::BroadcastPostEngineInit();
	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::PostEngineInit);
	LOG_TIME("post-init");

	if (FParse::Param(FCommandLine::Get(), TEXT("ShaderEnvironment")))
	{
		FString Error;
		if (!UE::Fuel::EnsureShaderEnvironment(&Error))
		{
			ExitOnBootError(FString::Printf(TEXT("-ShaderEnvironment: %s."), *Error));
		}
		LOG_TIME("shader environment");
	}

	// Last, before any command or tool runs. Registrations of modules that haven't started wait for them.
	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::EndOfEngineInit);
	LOG_TIME("end of engine init");

	// From here on, not during boot: what boot constructs or looks up is the host's, not something a command uses
	UE::Fuel::ClassUseModules::StartModulesOnClassUse();

	double PrevTimeMs = 0.0;
	for (const FTimingEntry& Entry : StartupTimings)
	{
		UE_LOGF(LogFuel, Display, ":::::: [%ls] Line %d, time: %.3fms (+%.3fms)", Entry.Desc, Entry.Line, Entry.TimeMs, Entry.TimeMs - PrevTimeMs);
		PrevTimeMs = Entry.TimeMs;
	}

	WriteStartupProfileJson(StartupTimings, Mode);
}

namespace UE::Fuel
{
	namespace Private
	{
		struct FShutdownCleanup
		{
			FString Name;
			TUniqueFunction<void()> Cleanup;
		};
		static TArray<FShutdownCleanup> ShutdownCleanups;
		static bool bShutdownCleanupsRan = false;

		static void RunShutdownCleanups()
		{
			check(IsInGameThread());
			while (ShutdownCleanups.Num() > 0)
			{
				FShutdownCleanup Entry = ShutdownCleanups.Pop(EAllowShrinking::No);
				UE_LOGF(LogFuel, Log, "Shutdown cleanup: %ls", *Entry.Name);
				Entry.Cleanup();
			}
			bShutdownCleanupsRan = true;
		}
	} // namespace Private

	void AddShutdownCleanup(const TCHAR* Name, TUniqueFunction<void()>&& Cleanup)
	{
		check(IsInGameThread());
		// Nothing is left to run it, so the system would stay up through the rest of shutdown
		if (!ensureMsgf(!Private::bShutdownCleanupsRan, TEXT("'%s' registered a shutdown cleanup after the cleanups ran; it won't run"), Name))
		{
			return;
		}
		Private::ShutdownCleanups.Add({ Name, MoveTemp(Cleanup) });
	}
} // namespace UE::Fuel

void FFuel::Shutdown()
{
	RequestEngineExit(TEXT("Quitting"));

	// Toolset->MCP adapter teardown is handled by ModelContextProtocolEditor's ShutdownModule.
	if (IModelContextProtocolModule* MCP = IModelContextProtocolModule::Get())
	{
		MCP->StopServer();
	}

	// Runs the engine's teardown too. Everything here goes before the app-level delegates, which is the order
	// FEngineLoop::Exit uses: it reaches GEngine->PreExit() long before AppPreExit() broadcasts OnPreExit.
	// The other way round, every OnPreExit/OnExit listener's teardown would run while the subsystem
	// collections and the editor world were still standing.
	UE::Fuel::Private::RunShutdownCleanups();

	// Other modules' ShutdownModule reach AssetTools through FAssetToolsModule::Get(), whose UObject is gone by the
	// time UnloadModulesAtShutdown runs them. FEngineLoop::Exit unloads it at this point for the same reason, so
	// those callers see the module as unloaded instead.
	FModuleManager::Get().UnloadModule("AssetTools", true);

	FCoreDelegates::OnPreExit.Broadcast();
	FCoreDelegates::OnExit.Broadcast();

	GIsRunning = 0;
	GLogConsole = nullptr;

	FlushAsyncLoading();

	IBulkDataRegistry::Shutdown();
	IPackageResourceManager::Shutdown();
	FModuleManager::Get().UnloadModule("AssetRegistry", true);

#if WITH_ENGINE
	UE::DerivedData::IoStore::TearDownIoDispatcher();
#endif
	FIoDispatcher::Shutdown();

	// Pairs with the Initialize in Startup, and must run before the UnloadModulesAtShutdown pass below.
	// GVirtualizationSystem is a Core global owning a manager from the Virtualization module; left to static
	// destruction its backend dtors hit FEventRef after TLazySingleton<TEventPool> is gone, tripping check(Ptr).
	// Mirrors FEngineLoop::Exit.
	UE::Virtualization::Shutdown();

	ShutdownRenderingThread();
	UE::Fuel::ShutdownRenderingBeforeModules();

	if (GCardRepresentationAsyncQueue != nullptr)
	{
		GCardRepresentationAsyncQueue->Shutdown();
		delete GCardRepresentationAsyncQueue;
		GCardRepresentationAsyncQueue = nullptr;
	}

	{
		SCOPED_BOOT_TIMING("UnloadModulesAtShutdown");
		FModuleManager::Get().UnloadModulesAtShutdown();
	}

	IStreamingManager::Shutdown();
	if (GThreadPool != nullptr)
	{
		GThreadPool->Destroy();
		delete GThreadPool;
		GThreadPool = nullptr;
	}

	// GLargeThreadPool only exists under WITH_EDITOR (QueuedThreadPool.h). This boot heap-allocates it
	// (Startup's low-level block / FuelBoot), unlike the original program which never owned it — so
	// we both Destroy() AND delete it here, mirroring GThreadPool above. The wrapper (GThreadPool) is torn
	// down first, then the pool it wraps (FQueuedThreadPoolWrapper::Destroy does not free the wrapped pool).
#if WITH_EDITOR
	if (GLargeThreadPool != nullptr)
	{
		GLargeThreadPool->Destroy();
		delete GLargeThreadPool;
		GLargeThreadPool = nullptr;
	}
#endif

	if (GBackgroundPriorityThreadPool != nullptr)
	{
		GBackgroundPriorityThreadPool->Destroy();
	}

	UE::Fuel::ShutdownRHI();
	FTaskGraphInterface::Shutdown();
}
