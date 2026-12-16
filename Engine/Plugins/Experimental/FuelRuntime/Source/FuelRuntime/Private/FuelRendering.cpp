// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FuelRendering.h"

#include "AssetCompilingManager.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/SceneCaptureComponentCube.h"
#include "Containers/Ticker.h"
#include "ContentStreaming.h"
#include "CoreGlobals.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "DistanceFieldAtlas.h"
#include "DumpGPU.h"
#include "DynamicRHI.h"
#include "EngineModule.h"
#include "GameFramework/Actor.h"
#include "GameFramework/WorldSettings.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "GlobalShaderCache.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Materials/Material.h"
#include "MeshCardBuild.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/ConfigUtilities.h"
#include "Misc/DelayedAutoRegister.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "PipelineStateCache.h"
#include "PixelFormat.h"
#include "RHI.h"
#include "RHIStrings.h"
#include "RenderUtils.h"
#include "Scalability.h"
#include "RendererInterface.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "SceneManagement.h"
#include "StateStream/StateStreamGameInterface.h"
#include "Settings/LevelEditorViewportSettings.h"
#include "Shader.h"
#include "ShaderCompiler.h"
#include "ShaderCore.h"
#include "ShaderParameterMetadata.h"
#include "Stats/Stats.h"
#include "SystemSettings.h"
#include "UObject/ObjectKey.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "OnDemandModules.h"
#include "FuelMinimalEngine.h"
#include "Fuel.h"

ENGINE_API void InitializeRenderingCVarsCaching();

namespace UE::Fuel
{
	namespace Private
	{
		bool bRenderingAvailable = false;

		bool bShaderEnvironmentAvailable = false;

		// Set once RHIInit has run, whether or not the bring-up then succeeded: what it created needs tearing down either way.
		bool bCreatedRHI = false;

		// Set when RHIInit ran and left no RHI that can render (a failed bring-up, or the shader environment's null RHI).
		// An RHI cannot be torn down and created again, so this is final.
		const TCHAR* FinalFailureReason = nullptr;

		const TCHAR* const MockDefaultMaterialPath = TEXT("/Engine/Transient.MockDefaultMaterial");

		// The configured values of the keys the mock replaced, raw (unexpanded).
		TArray<TPair<FString, FString>> ReplacedDefaultMaterialConfig;

		void SetDefaultMaterialConfig(bool bMock)
		{
			for (const TPair<FString, FString>& Entry : ReplacedDefaultMaterialConfig)
			{
				GConfig->SetString(TEXT("/Script/Engine.Engine"), *Entry.Key, bMock ? MockDefaultMaterialPath : *Entry.Value, GEngineIni);
			}
		}

		// The mock became every default material when it was created, since creating any material resolves them.
		void RestoreDefaultMaterials()
		{
			if (ReplacedDefaultMaterialConfig.IsEmpty())
			{
				return;
			}

			// The mock's default material loads may still be in flight; their completion resolves the default material
			// config, which must not find the restored names before ReinitializeDefaultMaterials loads them.
			FlushAsyncLoading();
			SetDefaultMaterialConfig(/*bMock*/ false);
			UMaterialInterface::ReinitializeDefaultMaterials();

			// UEngine reads some of the keys into config properties when it is created.
			for (const TPair<FString, FString>& Entry : ReplacedDefaultMaterialConfig)
			{
				FProperty* Property = GEngine->GetClass()->FindPropertyByName(FName(*Entry.Key));
				if (Property && Property->HasAnyPropertyFlags(CPF_Config))
				{
					GEngine->LoadConfig(nullptr, nullptr, UE::LCPF_None, Property);
				}
			}
			ReplacedDefaultMaterialConfig.Empty();
		}

		double LogStep(const TCHAR* Step, double StartSeconds)
		{
			const double Ms = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
			UE_LOGF(LogFuel, Display, "Rendering bring-up: %ls, %.1f ms", Step, Ms);
			return Ms;
		}

		// FEngineLoop::PreInit maps these early in boot (LaunchEngineLoop.cpp); Console maps none. Plugin directories
		// are mapped by their owning modules' StartupModule, which late registration starts as needed.
		void MapCoreShaderDirectories()
		{
			const TMap<FString, FString>& Mappings = AllShaderSourceDirectoryMappings();
			if (!Mappings.Contains(TEXT("/Engine")))
			{
				AddShaderSourceDirectoryMapping(TEXT("/Engine"), FPlatformProcess::ShaderDir());
			}
			const FString ProjectShaderDirectory = FPaths::Combine(FPaths::ProjectDir(), TEXT("Shaders"));
			if (!Mappings.Contains(TEXT("/Project")) && FPaths::DirectoryExists(ProjectShaderDirectory))
			{
				AddShaderSourceDirectoryMapping(TEXT("/Project"), ProjectShaderDirectory);
			}
			if (!Mappings.Contains(TEXT("/ShaderAutogen")))
			{
				const FString AutogenDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / TEXT("ShaderAutogen"));
				FPlatformFileManager::Get().GetPlatformFile().CreateDirectoryTree(*AutogenDirectory);
				AddShaderSourceDirectoryMapping(TEXT("/ShaderAutogen"), AutogenDirectory);
			}
		}

		// What FEngineLoop::PreInit runs immediately before RHIInit (LaunchEngineLoop.cpp).
		void CommitShaderRegistrations()
		{
			FShaderParametersMetadataRegistration::CommitAll();
			FShaderTypeRegistration::CommitAll();
			FShaderParametersMetadata::InitializeAllUniformBufferStructs();
			FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::PreRHIInit);
		}

		// What FEngineLoop::PreInit runs between RHIInit and the engine, plus FEngineLoop::PostInitRHI.
		void InitializeAfterRHI()
		{
			PipelineStateCache::Init();
			RenderUtilsInit();

			// Each of these sites asserts the global is null first, hence the guards.
			if (!GDistanceFieldAsyncQueue)
			{
				GDistanceFieldAsyncQueue = new FDistanceFieldAsyncQueue();
			}
			if (!GCardRepresentationAsyncQueue)
			{
				GCardRepresentationAsyncQueue = new FCardRepresentationAsyncQueue();
			}
			if (AllowShaderCompiling() && !GShaderCompilerStats)
			{
				GShaderCompilerStats = new FShaderCompilerStats();
			}
			if (!GShaderCompilingManager)
			{
				GShaderCompilingManager = new FShaderCompilingManager();
			}
			// Shader compilation needs it, starting with the shader path fixups in InitializeShaderTypes below
			if (AllowShaderCompiling())
			{
				InitializeShaderHashCache();
			}

			EShaderPermutationFlags PermutationFlags = EShaderPermutationFlags::None;
			bool bSupportCookedEditor = false;
			GConfig->GetBool(TEXT("CookedEditorSettings"), TEXT("bSupportCookedEditor"), bSupportCookedEditor, GGameIni);
			PermutationFlags |= bSupportCookedEditor ? EShaderPermutationFlags::HasEditorOnlyData : EShaderPermutationFlags::None;
			PermutationFlags |= ShouldCompileODSCOnlyShaders() ? EShaderPermutationFlags::IsODSCOnly : EShaderPermutationFlags::None;
			SetAdditionalShaderPermutationFlags(PermutationFlags);

			GetRendererModule();
			FShaderCompileUtilities::GenerateBrdfHeaders(GMaxRHIShaderPlatform);

			InitializeShaderTypes();
			FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::ShaderTypesReady);
		}

		void FinishRHIInitialization()
		{
			TArray<uint32> PixelFormatByteWidth;
			PixelFormatByteWidth.AddUninitialized(PF_MAX);
			for (int32 Index = 0; Index < PF_MAX; ++Index)
			{
				PixelFormatByteWidth[Index] = GPixelFormats[Index].BlockBytes;
			}
			RHIPostInit(PixelFormatByteWidth);

			ENQUEUE_RENDER_COMMAND(FuelInitializeSystemTextures)([](FRHICommandListImmediate& RHICmdList)
			{
				GetRendererModule().InitializeSystemTextures(RHICmdList);
			});
			// The engine loop creates these after its startup modules; this host had no RHI then. Before any render scene is created.
			GetRendererModule().CreateExtensions();
			FlushRenderingCommands();
		}

		// Engine state that boot or UEngine::Init would have set up, and that rendering reaches lazily otherwise.
		void InitializeRenderingState()
		{
			// UEngine::Init, which the minimal engine skips: the material quality level cache, and the special materials
			// and engine textures the renderer reads from the engine.
			InitializeRenderingCVarsCaching();

			// The project's asset manager pumps messages while it scans, and that asks FApp::HasFocus, which asserts on
			// desktop platforms until FPlatformApplicationMisc::PreInit sets a focus function; Console skips it.
			FApp::SetHasFocusFunction([]() { return true; });

			// Made when the device profile manager is created, only if the process could render then.
			InitializeSharedSamplerStates();
			CastChecked<UFuelMinimalEngine>(GEngine)->InitializeObjectReferencesForRendering();

			// Created on first use otherwise. Its PostInitProperties marks render state dirty, which asserts inside
			// SendAllEndOfFrameUpdates.
			GetDefault<ULevelEditorViewportSettings>();
		}

		// Console boots without an RHI, so the streaming manager switched texture streaming off then (r.TextureStreaming set
		// to 0 by code, which project settings cannot override) and every texture would upload all its mips.
		void EnableTextureStreaming()
		{
			if (!GRHISupportsTextureStreaming)
			{
				return;
			}
			FString Configured = TEXT("1");
			GConfig->GetString(TEXT("/Script/Engine.RendererSettings"), TEXT("r.TextureStreaming"), Configured, GEngineIni);
			if (IConsoleVariable* TextureStreaming = IConsoleManager::Get().FindConsoleVariable(TEXT("r.TextureStreaming")))
			{
				TextureStreaming->Set(*Configured, ECVF_SetByCode);
			}
			// Tick is the public way to have the collection add the texture streaming manager now that streaming is on.
			IStreamingManager::Get().Tick(/*DeltaTime*/ 0.0f);
		}

		// Content loaded while the process could not render skipped its render setup. Each type redoes its own on the broadcast.
		void CreateResourcesForLoadedContent()
		{
			FCoreRenderDelegates::BroadcastRenderingAvailable(ERenderingAvailablePhase::Resources);
			FCoreRenderDelegates::BroadcastRenderingAvailable(ERenderingAvailablePhase::DerivedResources);
			FCoreRenderDelegates::BroadcastRenderingAvailable(ERenderingAvailablePhase::Dependents);

			// So the first frame draws re-cached materials rather than their fallbacks.
			GShaderCompilingManager->FinishAllCompilation();
		}

		bool IsLiveWorld(const UWorld* World)
		{
			return IsValid(World) && !World->IsTemplate() && World->IsInitialized() && !World->bIsTearingDown && World->Scene;
		}

		bool NeedsRenderScene(const UWorld& World)
		{
			return World.GetShaderPlatform() != GMaxRHIShaderPlatform || !World.Scene->GetRenderScene() || World.Scene->GetShaderPlatform() != GMaxRHIShaderPlatform;
		}

		// FRendererModule::AllocateScene gives a process that is not a client (Console, like a commandlet) a no-op scene:
		// components register but get no scene proxies, so nothing draws. The scene RecreateScene makes starts empty,
		// so callers recreate it while the world's components are unregistered.
		void CreateRenderScene(UWorld& World)
		{
			// A world created before the RHI existed has the null RHI's shader platform, whose global shader map does not exist
			// even when its feature level matches the RHI's.
			if (World.GetShaderPlatform() != GMaxRHIShaderPlatform)
			{
				World.SetShaderPlatform(GMaxRHIShaderPlatform);
			}
			if (!World.Scene->GetRenderScene() || World.Scene->GetShaderPlatform() != GMaxRHIShaderPlatform)
			{
				TGuardValue<bool> ClientGuard(GIsClient, true);
				World.RecreateScene(/*bBroadcastChange*/ false);
			}
		}

		TAutoConsoleVariable<bool> CVarTickRendering(
			TEXT("Fuel.Rendering.Tick"),
			true,
			TEXT("Once rendering is up, Console's idle loop advances rendering as the engine tick would (UE::Fuel::TickRendering)."));

		TAutoConsoleVariable<bool> CVarGameViewCaptureDefaults(
			TEXT("Fuel.Rendering.GameViewCaptureDefaults"),
			true,
			TEXT("Scene captures created in this session in rendered worlds get what a game view has: a view state, and the project's ")
			TEXT("global illumination and reflection methods where the capture has not set its own. Captures loaded from disk are left alone."));

		FTSTicker::FDelegateHandle RenderTickerHandle;
		FDelegateHandle PostWorldInitializationHandle;

		// A world created after bring-up gets a no-op scene like any other (AllocateScene checks GIsClient), so it is given
		// its renderer scene here, usually before any of its components register.
		void OnPostWorldInitialization(UWorld* World, const FWorldInitializationValues InitializationValues)
		{
			if (!InitializationValues.bInitializeScenes || !IsLiveWorld(World) || !NeedsRenderScene(*World))
			{
				return;
			}
			const bool bAnyComponentsRegistered = World->GetLevels().ContainsByPredicate([](const ULevel* Level)
			{
				return Level && Level->bAreComponentsCurrentlyRegistered;
			});
			if (bAnyComponentsRegistered)
			{
				World->ClearWorldComponents();
			}
			// UWorld::InitWorld initializes the persistent level's rendering resources after this returns. RecreateScene
			// initializing them first would leave a volumetric lightmap grid manager that the level never frees, so it skips that level.
			ULevel* PersistentLevel = World->PersistentLevel;
			const bool bPersistentLevelVisible = PersistentLevel && PersistentLevel->bIsVisible;
			if (PersistentLevel)
			{
				PersistentLevel->bIsVisible = false;
			}
			CreateRenderScene(*World);
			if (PersistentLevel)
			{
				PersistentLevel->bIsVisible = bPersistentLevelVisible;
			}
			if (bAnyComponentsRegistered)
			{
				World->UpdateWorldComponents(/*bRerunConstructionScripts*/ false, /*bCurrentLevelOnly*/ false);
			}
		}

		// Each world's real time after the last TickRendering. A world whose real time differs is ticked by something else.
		TMap<TObjectKey<UWorld>, double> TickedWorldTimes;

		TSet<TObjectKey<USceneCaptureComponent>> CapturesWithGameViewDefaults;

		// Scene captures render without Lumen unless their settings ask for it; a game view uses the project's methods.
		void ApplyGameViewPostProcessSettings(FPostProcessSettings& Settings)
		{
			static const IConsoleVariable* GlobalIlluminationMethod = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DynamicGlobalIlluminationMethod"));
			static const IConsoleVariable* ReflectionMethod = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ReflectionMethod"));
			if (GlobalIlluminationMethod && !Settings.bOverride_DynamicGlobalIlluminationMethod)
			{
				Settings.bOverride_DynamicGlobalIlluminationMethod = true;
				Settings.DynamicGlobalIlluminationMethod = static_cast<EDynamicGlobalIlluminationMethod::Type>(GlobalIlluminationMethod->GetInt());
			}
			if (ReflectionMethod && !Settings.bOverride_ReflectionMethod)
			{
				Settings.bOverride_ReflectionMethod = true;
				Settings.ReflectionMethod = static_cast<EReflectionMethod::Type>(ReflectionMethod->GetInt());
			}
			const bool bUsesLumen = Settings.DynamicGlobalIlluminationMethod == EDynamicGlobalIlluminationMethod::Lumen || Settings.ReflectionMethod == EReflectionMethod::Lumen;
			if (bUsesLumen && !Settings.bOverride_LumenSurfaceCacheResolution)
			{
				Settings.bOverride_LumenSurfaceCacheResolution = true;
				Settings.LumenSurfaceCacheResolution = 1.0f;
			}
		}

		// Lumen, eye adaptation and temporal history all live in the view state, which a capture only keeps if asked.
		void ApplyGameViewDefaults(USceneCaptureComponent& Capture)
		{
			Capture.bAlwaysPersistRenderingState = true;
			if (USceneCaptureComponent2D* Capture2D = Cast<USceneCaptureComponent2D>(&Capture))
			{
				ApplyGameViewPostProcessSettings(Capture2D->PostProcessSettings);
			}
			else if (USceneCaptureComponentCube* CaptureCube = Cast<USceneCaptureComponentCube>(&Capture))
			{
				ApplyGameViewPostProcessSettings(CaptureCube->PostProcessSettings);
			}
		}

		// What the capture components' TickComponent does; nothing ticks components in Console.
		void TickCapture(USceneCaptureComponent& Capture)
		{
			if (USceneCaptureComponent2D* Capture2D = Cast<USceneCaptureComponent2D>(&Capture))
			{
				const bool bTiling = Capture2D->GetEnableOrthographicTiling();
				const int32 NumTiles = Capture2D->GetNumXTiles() * Capture2D->GetNumYTiles();
				if (Capture2D->bCaptureEveryFrame || (bTiling && Capture2D->TileID < NumTiles))
				{
					Capture2D->CaptureSceneDeferred();
				}
				if (bTiling && Capture2D->bCaptureEveryFrame && NumTiles > 0)
				{
					Capture2D->TileID = (Capture2D->TileID + 1) % NumTiles;
				}
				else if (bTiling && Capture2D->TileID < NumTiles)
				{
					++Capture2D->TileID;
				}
			}
			else if (USceneCaptureComponentCube* CaptureCube = Cast<USceneCaptureComponentCube>(&Capture))
			{
				if (CaptureCube->bCaptureEveryFrame)
				{
					CaptureCube->CaptureSceneDeferred();
				}
			}
		}
	}

	void InstallMockDefaultMaterial()
	{
		using namespace Private;
		GConfig->ForEachValueInSection(TEXT("/Script/Engine.Engine"), GEngineIni,
			[](FName KeyName, const FString& Value)
			{
				FString Key = KeyName.ToString();
				// Physical materials (DefaultPhysMaterialName, DefaultDestructiblePhysMaterialName) aren't render materials,
				// and the engine loads them without a renderer; pointed at the mock, they would never load
				if (Key.Contains(TEXT("Default")) && Key.Contains(TEXT("Material")) && !Key.Contains(TEXT("Color")) && !Key.Contains(TEXT("PhysMaterial")))
				{
					ReplacedDefaultMaterialConfig.Emplace(MoveTemp(Key), Value);
				}
			},
			/*bUseExpandedValues=*/false);
		SetDefaultMaterialConfig(/*bMock*/ true);
		UMaterial* MockMaterial = NewObject<UMaterial>(GetTransientPackage(), UMaterial::StaticClass(),
			FName(TEXT("MockDefaultMaterial")), RF_Transient | RF_MarkAsRootSet);
		// The mock stays loaded once rendering is up and compiles with every material. PostInitProperties gives it a new
		// StateId each process, which would miss the DDC every run; a fixed one keeps its shader map key stable.
		MockMaterial->StateId = FGuid(0x6D6F636B, 0x44656661, 0x756C744D, 0x6174FA11);
	}

	bool IsRenderingAvailable()
	{
		return Private::bRenderingAvailable;
	}

	void ShutdownRenderingBeforeModules()
	{
		if (!Private::bCreatedRHI)
		{
			return;
		}
		GetRendererModule().DestroyExtensions();

		// What UEditorEngine::PreExit does, which the minimal engine doesn't reach: finishes the shader symbol exports,
		// whose events otherwise outlive the event pool
		if (ITargetPlatformManagerModule* TargetPlatformManager = GetTargetPlatformManager())
		{
			ShutdownShaderCompilers(TargetPlatformManager->GetActiveTargetPlatforms());
		}
		ShutdownGlobalShaderMap();

		// FEngineLoop::AppPreExit deletes these; left running, the compiling thread outlives the statics it uses
		delete GShaderCompilingManager;
		GShaderCompilingManager = nullptr;
		delete GShaderCompilerStats;
		GShaderCompilerStats = nullptr;
	}

	void ShutdownRHI()
	{
		if (Private::bCreatedRHI)
		{
			RHIExit();
			Private::bCreatedRHI = false;
			Private::bRenderingAvailable = false;
			Private::bShaderEnvironmentAvailable = false;
		}
	}

	void ApplyRenderingSettings()
	{
		// Same order as FEngineLoop::PreInit; its streaming, garbage collection and network settings are left to the boot.
		GSystemSettings.Initialize(/*bHasEditorToken*/ true);
		UE::ConfigUtilities::ApplyCVarSettingsFromIni(TEXT("/Script/Engine.RendererSettings"), *GEngineIni, ECVF_SetByProjectSetting);
		UE::ConfigUtilities::ApplyCVarSettingsFromIni(TEXT("/Script/Engine.RendererOverrideSettings"), *GEngineIni, ECVF_SetByProjectSetting);
		Scalability::InitScalabilitySystem();
		UDeviceProfileManager::InitializeCVarsForActiveDeviceProfile();
		Scalability::LoadState(!GEditorSettingsIni.IsEmpty() ? GEditorSettingsIni : GGameUserSettingsIni);
	}

	bool EnsureShaderEnvironment(FString* OutError)
	{
		using namespace Private;
		check(IsInGameThread());

		if (bShaderEnvironmentAvailable || bRenderingAvailable)
		{
			return true;
		}
		if (GDynamicRHI || !Cast<UFuelMinimalEngine>(GEngine))
		{
			const TCHAR* Reason = GDynamicRHI ? TEXT("an RHI already exists that this bring-up did not create")
				: TEXT("the shader environment needs the minimal engine (-minimalengine)");
			UE_LOGF(LogFuel, Error, "Shader environment bring-up failed: %ls.", Reason);
			if (OutError)
			{
				*OutError = Reason;
			}
			return false;
		}
		const double StartSeconds = FPlatformTime::Seconds();

		RestoreDefaultMaterials();

		EnableLateShaderRegistration();
		MapCoreShaderDirectories();
		CommitShaderRegistrations();

		// Console boots with -nullrhi, so this creates no device.
		RHIInit(/*bHasEditorToken*/ false);
		bCreatedRHI = GDynamicRHI != nullptr;
		InitializeAfterRHI();

		// UMaterial::PostLoad rebuilds the expression list of a material saved without one through the material editor
		// module, which a full boot loads at start. Without the module such a material loads with no expressions, so
		// it is loaded before the engine's object references bring materials in.
		FModuleManager::Get().LoadModule(TEXT("MaterialEditor"));

		// The textures and materials the engine refers to by config, which material expressions use. UEngine::Init loads
		// them, and the minimal engine's does not.
		CastChecked<UFuelMinimalEngine>(GEngine)->InitializeObjectReferencesWithoutAssetManager();

		bShaderEnvironmentAvailable = true;
		FinalFailureReason = TEXT("the shader environment created the null RHI, and an RHI cannot be torn down and created again");
		UE_LOGF(LogFuel, Display, "Shader environment bring-up: done in %.1f ms (%ls)",
			(FPlatformTime::Seconds() - StartSeconds) * 1000.0, GDynamicRHI ? GDynamicRHI->GetName() : TEXT("no RHI"));
		return true;
	}

	bool EnsureRendering(FString* OutError)
	{
		using namespace Private;
		check(IsInGameThread());

		if (bRenderingAvailable)
		{
			return true;
		}
		static bool bBringingUpRendering = false;
		if (bBringingUpRendering)
		{
			if (OutError)
			{
				*OutError = TEXT("rendering bring-up is already in progress");
			}
			return false;
		}
		TGuardValue<bool> BringUpGuard(bBringingUpRendering, true);
		if (FinalFailureReason)
		{
			if (OutError)
			{
				*OutError = FinalFailureReason;
			}
			return false;
		}
		if (GDynamicRHI || !Cast<UFuelMinimalEngine>(GEngine))
		{
			const TCHAR* Reason = GDynamicRHI ? TEXT("an RHI already exists that this bring-up did not create")
				: TEXT("rendering needs the minimal engine (-minimalengine)");
			UE_LOGF(LogFuel, Error, "Rendering bring-up failed: %ls.", Reason);
			if (OutError)
			{
				*OutError = Reason;
			}
			return false;
		}
		const double StartSeconds = FPlatformTime::Seconds();
		double StepStart = StartSeconds;

		RestoreDefaultMaterials();
		LogStep(TEXT("default materials restored"), StepStart);
		StepStart = FPlatformTime::Seconds();

		// Finished while the process still cannot render, so the broadcast redoes their render setup with the rest.
		// One finishing after the switch would do only half, such as a texture resource bound to an uninitialized reference.
		FAssetCompilingManager::Get().FinishAllCompilation();
		FlushAsyncLoading();
		LogStep(TEXT("builds and loads finished"), StepStart);
		StepStart = FPlatformTime::Seconds();

		// Both gate FApp::CanEverRender, which RHIInit reads. The engine only sets the commandlet one from
		// FEngineLoop::PreInit, which Console skips, and Console runs commands as commandlets.
		FCoreRenderDelegates::BeginRenderingBringUp();
		FApp::SetNullRHIRequested(false);
		PRIVATE_GAllowCommandletRendering = true;

#if STATS
		// Rendering records stats into the thread-stats TLS slot FEngineLoop::PreInit allocates; the curated boot skips it.
		if (!FThreadStats::IsThreadingReady())
		{
			FThreadStats::StartThread();
		}
#endif

		// Components registered before now queued render resources to initialize once an RHI exists, and some of those
		// (a physics field's buffers) need global shaders, which do not exist until after RHIInit. Unregister them now and
		// register them again once rendering is up.
		TArray<UWorld*> LoadedWorlds;
		for (TObjectIterator<UWorld> It; It; ++It)
		{
			if (IsLiveWorld(*It))
			{
				It->ClearWorldComponents();
				LoadedWorlds.Add(*It);
			}
		}

		EnableLateShaderRegistration();
		MapCoreShaderDirectories();
		CommitShaderRegistrations();
		LogStep(TEXT("shader registrations committed"), StepStart);

		StepStart = FPlatformTime::Seconds();
		RHIInit(/*bHasEditorToken*/ false);
		bCreatedRHI = GDynamicRHI != nullptr;
		LogStep(*FString::Printf(TEXT("RHIInit (%ls)"), GDynamicRHI ? GDynamicRHI->GetName() : TEXT("none")), StepStart);
		if (!GDynamicRHI || GUsingNullRHI)
		{
			const TCHAR* Reason = TEXT("RHIInit did not create an RHI that can render");
			FinalFailureReason = Reason;
			UE_LOGF(LogFuel, Error, "Rendering bring-up failed: %ls.", Reason);
			if (OutError)
			{
				*OutError = Reason;
			}
			FApp::SetNullRHIRequested(true);
			PRIVATE_GAllowCommandletRendering = false;
			FCoreRenderDelegates::EndRenderingBringUp();
			for (UWorld* World : LoadedWorlds)
			{
				World->UpdateWorldComponents(/*bRerunConstructionScripts*/ false, /*bCurrentLevelOnly*/ false);
			}
			return false;
		}

		StepStart = FPlatformTime::Seconds();
		InitializeAfterRHI();
		LogStep(TEXT("shader types initialized"), StepStart);

		StepStart = FPlatformTime::Seconds();
		UE::EngineRuntime::LoadGlobalShaderMap(GMaxRHIFeatureLevel, /*bRefreshShaderMap*/ false);
		// D3D12 compiles global shaders asynchronously, and boot only gets away with that because the engine blocks
		// before anything renders.
		GShaderCompilingManager->ProcessAsyncResults(/*bLimitExecutionTime*/ false, /*bBlockOnGlobalShaderCompletion*/ true);
		LogStep(TEXT("global shaders ready"), StepStart);

		StepStart = FPlatformTime::Seconds();
		FinishRHIInitialization();
		InitializeRenderingState();
		EnableTextureStreaming();
		LogStep(TEXT("system textures and rendering state"), StepStart);

		StepStart = FPlatformTime::Seconds();
		CreateResourcesForLoadedContent();
		for (UWorld* World : LoadedWorlds)
		{
			CreateRenderScene(*World);
			World->UpdateWorldComponents(/*bRerunConstructionScripts*/ false, /*bCurrentLevelOnly*/ false);
		}
		FCoreRenderDelegates::BroadcastRenderingAvailable(ERenderingAvailablePhase::PostScenes);
		FCoreRenderDelegates::EndRenderingBringUp();
		LogStep(TEXT("render resources for loaded content"), StepStart);

		bRenderingAvailable = true;
		UE_LOGF(LogFuel, Display, "Rendering bring-up: done in %.1f ms (%ls, %ls)",
			(FPlatformTime::Seconds() - StartSeconds) * 1000.0, GDynamicRHI->GetName(), *LexToString(GMaxRHIShaderPlatform));

		// The engine's object references exist now, which modules started after boot held their handlers back for.
		OnDemandModules::BroadcastDeferredPostEngineInit();

		RenderTickerHandle = FTSTicker::GetCoreTicker().AddTicker(TEXT("Fuel.Rendering"), 0.0f, [](float DeltaSeconds)
		{
			if (CVarTickRendering.GetValueOnGameThread())
			{
				TickRendering(DeltaSeconds);
			}
			return true;
		});
		PostWorldInitializationHandle = FWorldDelegates::OnPostWorldInitialization.AddStatic(&OnPostWorldInitialization);
		AddShutdownCleanup(TEXT("Rendering tick"), []()
		{
			FTSTicker::GetCoreTicker().RemoveTicker(RenderTickerHandle);
			RenderTickerHandle.Reset();
			FWorldDelegates::OnPostWorldInitialization.Remove(PostWorldInitializationHandle);
			PostWorldInitializationHandle.Reset();
		});
		return true;
	}

	bool PrepareWorldForRendering(UWorld* World, FString* OutError)
	{
		check(IsInGameThread());

		if (!Private::bRenderingAvailable || !Private::IsLiveWorld(World))
		{
			const TCHAR* Reason = !Private::bRenderingAvailable ? TEXT("rendering has not been brought up")
				: !World ? TEXT("no world") : TEXT("the world is not initialized, is being torn down or has no scene");
			UE_LOGF(LogFuel, Error, "Preparing a world for rendering failed: %ls.", Reason);
			if (OutError)
			{
				*OutError = Reason;
			}
			return false;
		}

		// Worlds loaded before rendering came up got their scene then. One created since still has a no-op scene.
		if (Private::NeedsRenderScene(*World))
		{
			World->ClearWorldComponents();
			Private::CreateRenderScene(*World);
			World->UpdateWorldComponents(/*bRerunConstructionScripts*/ false, /*bCurrentLevelOnly*/ false);
		}
		return World->Scene->GetRenderScene() != nullptr;
	}

	void TickRendering(const float DeltaSeconds)
	{
		check(IsInGameThread());
		using namespace Private;

		// Console's prepared worlds, or the editor's when it renders as the reference.
		const UFuelMinimalEngine* MinimalEngine = Cast<UFuelMinimalEngine>(GEngine);
		TArray<UWorld*, TInlineAllocator<4>> RenderedWorlds;
		for (TObjectIterator<UWorld> It; It; ++It)
		{
			if (IsLiveWorld(*It) && It->Scene->GetRenderScene() && (!MinimalEngine || !MinimalEngine->GetPlayWorlds().IsManagedPlayWorld(*It)))
			{
				RenderedWorlds.Add(*It);
			}
		}

		// Views take their frame time from the world: auto exposure and other effects that settle over time need it to move.
		for (UWorld* World : RenderedWorlds)
		{
			// As UWorld::Tick does: real time moves by the raw delta, unpaused and game time by the dilated, clamped one, game time only while unpaused.
			double& TickedTime = TickedWorldTimes.FindOrAdd(World, -1.0);
			if (TickedTime < 0.0 || World->RealTimeSeconds == TickedTime)
			{
				float GameDeltaSeconds = DeltaSeconds;
				if (AWorldSettings* WorldSettings = World->GetWorldSettings(/*bCheckStreamingPersistent*/ false, /*bChecked*/ false))
				{
					GameDeltaSeconds = WorldSettings->FixupDeltaSeconds(DeltaSeconds * WorldSettings->GetEffectiveTimeDilation(), DeltaSeconds);
				}
				World->RealTimeSeconds += DeltaSeconds;
				World->UnpausedTimeSeconds += GameDeltaSeconds;
				World->DeltaTimeSeconds = GameDeltaSeconds;
				World->DeltaRealTimeSeconds = DeltaSeconds;
				if (!World->IsPaused())
				{
					World->TimeSeconds += GameDeltaSeconds;
				}
			}
			TickedTime = World->RealTimeSeconds;
		}
		for (auto It = TickedWorldTimes.CreateIterator(); It; ++It)
		{
			if (!RenderedWorlds.Contains(It.Key().ResolveObjectPtr()))
			{
				It.RemoveCurrent();
			}
		}

		PumpAsyncRenderingWork(DeltaSeconds);

		bool bHasCaptures = false;
		const bool bGameViewDefaults = CVarGameViewCaptureDefaults.GetValueOnGameThread();
		// Only this tick's captures are kept; one that comes back gets the defaults again, which leave its own settings alone.
		TSet<TObjectKey<USceneCaptureComponent>> CapturesSeen;
		for (TObjectIterator<USceneCaptureComponent> It(RF_ClassDefaultObject | RF_BeginDestroyed, EInternalObjectFlags::Garbage); It; ++It)
		{
			USceneCaptureComponent* Capture = *It;
			if (Capture->IsTemplate() || !Capture->IsRegistered() || !RenderedWorlds.Contains(Capture->GetWorld()))
			{
				continue;
			}
			bHasCaptures = true;

			CapturesSeen.Add(Capture);
			// Changing a capture loaded from a level or Blueprint would be written back by a save in the same session.
			const AActor* Owner = Capture->GetOwner();
			const bool bLoaded = Capture->HasAnyFlags(RF_WasLoaded) || (Owner && Owner->HasAnyFlags(RF_WasLoaded));
			if (bGameViewDefaults && !bLoaded && !CapturesWithGameViewDefaults.Contains(Capture))
			{
				ApplyGameViewDefaults(*Capture);
			}
			if (Capture->IsComponentTickEnabled())
			{
				TickCapture(*Capture);
			}
		}
		CapturesWithGameViewDefaults = bGameViewDefaults ? MoveTemp(CapturesSeen) : TSet<TObjectKey<USceneCaptureComponent>>();

		// What FEngineLoop::Tick brackets a frame with, rendering only the scene captures since Console has no viewport.
		if (bHasCaptures)
		{
			const TSet<FSceneInterface*>& AllocatedScenes = GetRendererModule().GetAllocatedScenes();
			TArray<FSceneInterface*, TInlineAllocator<4>> Scenes;
			Scenes.Reserve(AllocatedScenes.Num());
			for (FSceneInterface* Scene : AllocatedScenes)
			{
				// Skip managed play-world scenes so idle ticks never call StartFrame/EndFrame on them and
				// wipe FVelocitySceneExtension previous transforms between deterministic TickWorld steps.
				if (MinimalEngine && MinimalEngine->GetPlayWorlds().IsManagedPlayWorld(Scene->GetWorld()))
				{
					continue;
				}
				Scenes.Add(Scene);
			}
			ExecuteRenderFrame(Scenes, [&RenderedWorlds]()
			{
				for (UWorld* World : RenderedWorlds)
				{
					// Captures take their frame number from the scene, which otherwise only a viewport's view family advances.
					World->Scene->IncrementFrameNumber();
					World->SendAllEndOfFrameUpdates();
					USceneCaptureComponent::UpdateDeferredCaptures(World->Scene);
				}
			});
		}
	}

	void ApplyGameViewCaptureDefaults(USceneCaptureComponent& Capture)
	{
		Private::ApplyGameViewDefaults(Capture);
	}

	bool ShouldApplyGameViewCaptureDefaults()
	{
		return Private::CVarGameViewCaptureDefaults.GetValueOnGameThread();
	}

	void PumpAsyncRenderingWork(const float DeltaSeconds)
	{
		check(IsInGameThread());
		// Distance fields and mesh cards, which Lumen traces, finish through the asset compiling manager too.
		FAssetCompilingManager::Get().ProcessAsyncTasks(/*bLimitExecutionTime*/ true);
		IStreamingManager::Get().Tick(DeltaSeconds);
		if (GShaderCompilingManager)
		{
			GShaderCompilingManager->ProcessAsyncResults(/*bLimitExecutionTime*/ true, /*bBlockOnGlobalShaderCompletion*/ false);
		}
	}

	void ExecuteRenderFrame(const TConstArrayView<FSceneInterface*> Scenes, const TFunctionRef<void()> Body)
	{
		check(IsInGameThread());

		++GFrameCounter;
		++GFrameNumber;
		FCoreDelegates::OnBeginFrame.Broadcast();
		ENQUEUE_RENDER_COMMAND(FuelBeginFrame)([CurrentFrameCounter = GFrameCounter](FRHICommandListImmediate& RHICmdList)
		{
			GFrameCounterRenderThread = CurrentFrameCounter;
			++GFrameNumberRenderThread;
			FCoreDelegates::OnBeginFrameRT.Broadcast();
		});
		for (FSceneInterface* Scene : Scenes)
		{
			ENQUEUE_RENDER_COMMAND(FuelSceneStartFrame)([Scene](FRHICommandListImmediate& RHICmdList)
			{
				Scene->StartFrame();
			});
		}

		Body();

		for (FSceneInterface* Scene : Scenes)
		{
			ENQUEUE_SCENE_UPDATE(FuelSceneEndFrame, Scene)([Scene, TickTime = Scene->GetTickTime()](FRHICommandListImmediate& RHICmdList)
			{
				Scene->EndFrame(RHICmdList, TickTime);
			});
		}

		ENQUEUE_RENDER_COMMAND(FuelEndFrame)([](FRHICommandListImmediate& RHICmdList)
		{
			FCoreDelegates::OnEndFrameRT.Broadcast();
			RHICmdList.EndFrame();
		});
		FCoreDelegates::OnEndFrame.Broadcast();
#if WITH_DUMPGPU
		UE::RenderCore::DumpGPU::TickEndFrame();
#endif
		// Frames queued faster than the GPU renders them would pile up; the engine loop waits here too.
		FFrameEndSync::Sync(FFrameEndSync::EFlushMode::EndFrame);
	}
}
