// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Part of LaunchLoop.cpp, which programs compile into their own module, so this cannot be a source file of Launch.
// The RHI, shaders and the Slate renderer, as one step table that runs top to bottom.

#if WITH_ENGINE

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
// What the shader library step found out about the runtime feature level switch, for the global shader step.
static bool GFLSwitchSecondaryGlobalLibraryOpen = false;
static bool GFLSwitchMaterialSetupPerformed = false;
#endif

static void PreInitHMDDevice(UE::MainLoop::FContext&)
{
	SCOPED_BOOT_TIMING("PreInitHMDDevice()");
	FEngineLoop::PreInitHMDDevice();
}

static void InitRHI(UE::MainLoop::FContext& Context)
{
	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::PreRHIInit);
	GLaunch.PreInit.SlowTaskPtr->EnterProgressFrame(5, NSLOCTEXT("LaunchEngineLoop", "InitializingRHI", "Initializing Render Hardware Interface..."));
	SCOPED_BOOT_TIMING("RHIInit");
	// Initialize the RHI.
	RHIInit(Context.Find<FLaunchMode>(GLaunchModeStep)->bHasEditorToken);
	// Scalability started before the RHI: hand it the RHI's shader platform
	FEngineRuntimeModule::Get().OnRHIInitialized();
}

static void InitPipelineStateCache(UE::MainLoop::FContext&)
{
	SCOPED_BOOT_TIMING("PipelineStateCacheInit");
	PipelineStateCache::Init();
}

static void InitRenderUtils(UE::MainLoop::FContext&)
{
	UE_SCOPED_ENGINE_ACTIVITY(TEXT("Initializing Render Settings"));
	SCOPED_BOOT_TIMING("RenderUtilsInit");
	// One-time initialization of global variables based on engine configuration.
	RenderUtilsInit();
}

static void InitShaderCodeLibrary(UE::MainLoop::FContext&)
{
#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	const EShaderPlatform FLSwitchSecondarySP = GShaderPlatformForFeatureLevel[ERHIFeatureLevel::ES3_1];
#endif
	bool bUseCodeLibrary = FPlatformProperties::RequiresCookedData() || GAllowCookedDataInEditorBuilds;

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	// RFLS requires shader libraries, which requires cooked data.
	if (AllowRuntimeFeatureLevelSwitch() && !FPlatformProperties::RequiresCookedData())
	{
		// Give up on RFLS.
		GRuntimeFeatureLevelOverride = ERHIFeatureLevel::Num;
		DisableRuntimeFeatureLevelSwitch();
	}
#endif

	if (bUseCodeLibrary)
	{
		{
			SCOPED_BOOT_TIMING("FShaderCodeLibrary::InitForRuntime");
			// Will open material shader code storage if project was packaged with it
			// This only opens the Global shader library, which is always in the content dir.
			FShaderCodeLibrary::InitForRuntime(GMaxRHIShaderPlatform);
		}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
		if (AllowRuntimeFeatureLevelSwitch() && FPlatformProperties::RequiresCookedData())
		{
			const bool bFLSwitchPlatformPair = CanRuntimeFeatureLevelSwitchBetween(GMaxRHIShaderPlatform, FLSwitchSecondarySP);
			const TCHAR* FLSwitchSettingMismatch = bFLSwitchPlatformPair ? FindRuntimeFeatureLevelSwitchSettingMismatch(GMaxRHIShaderPlatform, FLSwitchSecondarySP) : nullptr;
			if (FLSwitchSettingMismatch != nullptr)
			{
				// Give up on RFLS.
				UE_LOGF(LogInit, Warning, "FLSwitch: %ls differs between %ls and %ls; runtime feature level switching disabled", FLSwitchSettingMismatch, *LexToString(GMaxRHIShaderPlatform), *LexToString(FLSwitchSecondarySP));
				GRuntimeFeatureLevelOverride = ERHIFeatureLevel::Num;
				DisableRuntimeFeatureLevelSwitch();
			}
			else if (bFLSwitchPlatformPair)
			{
				SCOPED_BOOT_TIMING("FLSwitch::OpenSecondaryGlobalLibrary");
				UE_LOGF(LogInit, Display, "FLSwitch: runtime feature level switch enabled, making %ls resident as secondary shader platform", *LexToString(FLSwitchSecondarySP));
				if (FShaderCodeLibrary::OpenLibraryForPlatform(TEXT("Global"), FPaths::ProjectContentDir(), FLSwitchSecondarySP))
				{
					// RFLS is a go!
					GFLSwitchSecondaryGlobalLibraryOpen = true;
					GFLSwitchMaterialSetupPerformed = true;

					// Update the required feature levels before any materials are created.
					UMaterialInterface::SetGlobalRequiredFeatureLevel(ERHIFeatureLevel::ES3_1, true);

					// Possible DLSS support needs to be decided now because we can't re-enable after module startup.
					if (IConsoleVariable* NGXEnableCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.NGX.Enable")))
					{
						NGXEnableCVar->Set(1, ECVF_SetByGameOverride);
					}
				}
				else
				{
					// Give up on RFLS.
					UE_LOGF(LogInit, Warning, "FLSwitch: failed to open the secondary Global shader library for %ls (shader format not cooked?); runtime feature level switching disabled", *LexToString(FLSwitchSecondarySP));
					GRuntimeFeatureLevelOverride = ERHIFeatureLevel::Num;
					DisableRuntimeFeatureLevelSwitch();
				}
			}
			else
			{
				// Give up on RFLS.
				const bool bSecondaryKnown = IsRuntimeFeatureLevelSwitchSecondaryPlatform(FLSwitchSecondarySP);
				UE_CLOGF(!bSecondaryKnown, LogInit, Warning, "FLSwitch: r.AllowRuntimeFeatureLevelSwitch is set but the active RHI does not map ES3_1 to a switchable mobile platform (got %ls); runtime feature level switching disabled", *LexToString(FLSwitchSecondarySP));
				UE_CLOGF(bSecondaryKnown && GMaxRHIShaderPlatform == FLSwitchSecondarySP, LogInit, Display, "FLSwitch: already rendering %ls natively; no secondary residency needed, runtime feature level switching disabled", *LexToString(FLSwitchSecondarySP));
				UE_CLOGF(bSecondaryKnown && GMaxRHIShaderPlatform != FLSwitchSecondarySP, LogInit, Display, "FLSwitch: pinned platform %ls cannot host the switch to %ls; runtime feature level switching disabled", *LexToString(GMaxRHIShaderPlatform), *LexToString(FLSwitchSecondarySP));
				GRuntimeFeatureLevelOverride = ERHIFeatureLevel::Num;
				DisableRuntimeFeatureLevelSwitch();
			}
		}
#endif // WITH_RUNTIME_FEATURE_LEVEL_SWITCH

#if !UE_EDITOR
		// Cooked data only - but also requires the code library - game only
		if (FPlatformProperties::RequiresCookedData())
		{
			SCOPED_BOOT_TIMING("FShaderPipelineCache::Initialize");
			// Initialize the pipeline cache system. Opening is deferred until the manual call to
			// OpenPipelineFileCache below, after content pak's ShaderCodeLibraries are loaded.
			FShaderPipelineCache::Initialize(GMaxRHIShaderPlatform);
		}
#endif //!UE_EDITOR
	}
}

#if WITH_ODSC
static void CreateODSCManager(UE::MainLoop::FContext&)
{
	check(!GODSCManager);
	GODSCManager = new FODSCManager();
}
#endif

static void CreateShaderCompilingManager(UE::MainLoop::FContext&)
{
	if (!FPlatformProperties::RequiresCookedData())
	{
#if WITH_EDITORONLY_DATA
		{
			// Ensure that DDC is initialized from the game thread.
			UE_SCOPED_ENGINE_ACTIVITY(TEXT("Initializing Derived Data Cache"));
			SCOPED_BOOT_TIMING("InitDerivedData");
			UE::DerivedData::GetCache();
			UE::DerivedData::GetBuild();
			FModuleManager::Get().LoadModule("DerivedDataBuildExecutor");
		}
#endif

#if WITH_EDITOR	
		if (UE::Virtualization::ShouldInitializePreSlate())
		{
			// Explicit initialization of the virtualization system, before slate has initialized and we cannot show error dialogs 
			UE::Virtualization::Initialize(UE::Virtualization::EInitializationFlags::None);
		}
#endif //WITH_EDITOR

		check(!GDistanceFieldAsyncQueue);
		GDistanceFieldAsyncQueue = new FDistanceFieldAsyncQueue();

		check(!GCardRepresentationAsyncQueue);
		GCardRepresentationAsyncQueue = new FCardRepresentationAsyncQueue();

		if (AllowShaderCompiling())
		{
			check(!GShaderCompilerStats);
			GShaderCompilerStats = new FShaderCompilerStats();

			check(!GShaderCompilingManager);
			GShaderCompilingManager = new FShaderCompilingManager();

			// Shader hash cache is required only for shader compilation.
			InitializeShaderHashCache();
		}
		else
		{
			// create a manager, but it won't do anything internally
			GShaderCompilingManager = new FShaderCompilingManager();
		}
	}
}

static void SetShaderPermutationFlags(UE::MainLoop::FContext&)
{
	EShaderPermutationFlags Flags = EShaderPermutationFlags::None;
	
	bool bSupportCookedEditor = false;
	GConfig->GetBool(TEXT("CookedEditorSettings"), TEXT("bSupportCookedEditor"), bSupportCookedEditor, GGameIni);
	Flags |= bSupportCookedEditor ? EShaderPermutationFlags::HasEditorOnlyData : EShaderPermutationFlags::None;
	
	const bool bShouldCompileODSCOnlyShaders = ShouldCompileODSCOnlyShaders();
	Flags |= bShouldCompileODSCOnlyShaders ? EShaderPermutationFlags::IsODSCOnly : EShaderPermutationFlags::None;

	SetAdditionalShaderPermutationFlags(Flags);
}

#if !UE_SERVER
static void LoadRendererModule(UE::MainLoop::FContext&)
{
	SCOPED_BOOT_TIMING("GetRendererModule");
	// Cache the renderer module in the main thread so that we can safely retrieve it later from the rendering thread.
	GetRendererModule();
}
#endif

static void InitShaderTypes(UE::MainLoop::FContext&)
{
	if (AllowShaderCompiling())
	{
		UE_SCOPED_ENGINE_ACTIVITY(TEXT("Initializing Shader Types"));
		SCOPED_BOOT_TIMING("InitializeShaderTypes");

#if WITH_EDITOR
		// Explicitly generate AutogenShaderHeaders.ush prior to shader type initialization
		// (since that process will load and cache this header as a sideeffect)
		FShaderCompileUtilities::GenerateBrdfHeaders(GMaxRHIShaderPlatform);
#endif

		// Initialize shader types before loading any shaders
		InitializeShaderTypes();
	}

	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::ShaderTypesReady);
}

static void LoadGlobalShaders(UE::MainLoop::FContext& Context)
{
#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	const EShaderPlatform FLSwitchSecondarySP = GShaderPlatformForFeatureLevel[ERHIFeatureLevel::ES3_1];
#endif
	GLaunch.PreInit.SlowTaskPtr->EnterProgressFrame(25, NSLOCTEXT("LaunchEngineLoop", "CompileGlobalShaderMap", "Compiling Global Shaders..."));

	// Load the global shaders
	if (AllowGlobalShaderLoad())
	{
		LLM_SCOPE(ELLMTag::Shaders);
		SCOPED_BOOT_TIMING("CompileGlobalShaderMap");
		UE::EngineRuntime::LoadGlobalShaderMap(GMaxRHIFeatureLevel, false);
		if (IsEngineExitRequested())
		{
			// This means we can't continue without the global shader map.
			Context.RequestExit(TEXT("The global shader map did not load"), 1);
			return;
		}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
		if (GFLSwitchSecondaryGlobalLibraryOpen)
		{
			// Match logic above to give secondary global shaders the same treatment.
			SCOPED_BOOT_TIMING("FLSwitch::CompileGlobalShaderMapES31");
			UE::EngineRuntime::LoadGlobalShaderMap(FLSwitchSecondarySP, false);
			if (IsEngineExitRequested())
			{
				Context.RequestExit(TEXT("The secondary global shader map did not load"), 1);
				return;
			}

			UE_CLOGF(GGlobalShaderMap[FLSwitchSecondarySP] != nullptr, LogInit, Display, "FLSwitch: secondary global shader map loaded for %ls", *LexToString(FLSwitchSecondarySP));
			if (GGlobalShaderMap[FLSwitchSecondarySP] == nullptr)
			{
				// Give up on RFLS.
				UE_LOGF(LogInit, Warning, "FLSwitch: failed to load secondary global shader map for %ls; runtime feature level switching disabled", *LexToString(FLSwitchSecondarySP));
				GRuntimeFeatureLevelOverride = ERHIFeatureLevel::Num;
				UMaterialInterface::SetGlobalRequiredFeatureLevel(ERHIFeatureLevel::ES3_1, false);
				DisableRuntimeFeatureLevelSwitch();
				GFLSwitchSecondaryGlobalLibraryOpen = false;
			}

		}
#endif // WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	if (GFLSwitchSecondaryGlobalLibraryOpen && GGlobalShaderMap[FLSwitchSecondarySP] == nullptr)
	{
		// Give up on RFLS.
		UE_LOGF(LogInit, Warning, "FLSwitch: secondary global shader map not loaded (global shader load skipped this boot); runtime feature level switching disabled");
		GRuntimeFeatureLevelOverride = ERHIFeatureLevel::Num;
		UMaterialInterface::SetGlobalRequiredFeatureLevel(ERHIFeatureLevel::ES3_1, false);
		DisableRuntimeFeatureLevelSwitch();
		GFLSwitchSecondaryGlobalLibraryOpen = false;
	}

	// Calling SetGlobalRequiredFeatureLevel means we need to pull these into the GC disregard set.
	// This is true even if we gave up on RFLS, which is why there were multiple local status bools.
	if (GFLSwitchMaterialSetupPerformed)
	{
		UMaterialShaderQualitySettings* QualitySettings = UMaterialShaderQualitySettings::Get();
		QualitySettings->GetShaderPlatformQualitySettings(GMaxRHIShaderPlatform);
		QualitySettings->GetShaderPlatformQualitySettings(FLSwitchSecondarySP);
	}
#endif // WITH_RUNTIME_FEATURE_LEVEL_SWITCH

	GLaunch.PreInit.SlowTaskPtr->EnterProgressFrame(5);
}

static void CreateMoviePlayerStep(UE::MainLoop::FContext&)
{
	SCOPED_BOOT_TIMING("CreateMoviePlayer");
	CreateMoviePlayer();
}

static void CreatePreLoadScreenManager(UE::MainLoop::FContext&)
{
	if (FPreLoadScreenManager::ArePreLoadScreensEnabled())
	{
		SCOPED_BOOT_TIMING("FPreLoadScreenManager::Create");
		FPreLoadScreenManager::Create();
		ensure(FPreLoadScreenManager::Get());
	}
}

#if PLATFORM_SUPPORTS_EARLY_MOVIE_PLAYBACK
// If platforms support early movie playback we have to start the rendering thread much earlier
static void InitRenderingThreadEarly(UE::MainLoop::FContext&)
{
	SCOPED_BOOT_TIMING("PostInitRHI");
	FEngineLoop::PostInitRHI();

	InitRenderingThread();
}
#endif

static void InitSlateRenderer(UE::MainLoop::FContext& Context)
{
	FEmbeddedCommunication::ForceTick(4);

#if !UE_SERVER// && !UE_EDITOR
	if (!IsRunningDedicatedServer() && !IsRunningCommandlet())
	{
		TSharedPtr<FSlateRenderer> SlateRenderer = GUsingNullRHI ?
			FModuleManager::Get().LoadModuleChecked<ISlateNullRendererModule>("SlateNullRenderer").CreateSlateNullRenderer() :
			FModuleManager::Get().GetModuleChecked<ISlateRHIRendererModule>("SlateRHIRenderer").CreateSlateRHIRenderer();
		TSharedRef<FSlateRenderer> SlateRendererSharedRef = SlateRenderer.ToSharedRef();

		{
			SCOPED_BOOT_TIMING("CurrentSlateApp.InitializeRenderer");
			// If Slate is being used, initialize the renderer after RHIInit
			FSlateApplication& CurrentSlateApp = FSlateApplication::Get();
			CurrentSlateApp.InitializeRenderer(SlateRendererSharedRef);
		}

		{
			SCOPED_BOOT_TIMING("FEngineFontServices::Create");
			// Create the engine font services now that the Slate renderer is ready
			FEngineFontServices::Create();
		}

		{
			SCOPED_BOOT_TIMING("LoadModulesForProject(ELoadingPhase::PostSplashScreen)");
			// Load up all modules that need to hook into the custom splash screen
			if (!UE::Projects::LoadModulesForPhase(ELoadingPhase::PostSplashScreen))
			{
				Context.RequestExit(TEXT("Failed to load the PostSplashScreen modules"), 1);
				return;
			}
		}

		{
			SCOPED_BOOT_TIMING("PlayFirstPreLoadScreen");

			if (FPreLoadScreenManager::Get())
			{
				{
					SCOPED_BOOT_TIMING("PlayFirstPreLoadScreen - FPreLoadScreenManager::Get()->Initialize");
					// initialize and present custom splash screen
					FPreLoadScreenManager::Get()->Initialize(SlateRendererSharedRef.Get());
				}

				if (FPreLoadScreenManager::Get()->HasRegisteredPreLoadScreenType(EPreLoadScreenTypes::CustomSplashScreen))
				{
					FPreLoadScreenManager::Get()->PlayFirstPreLoadScreen(EPreLoadScreenTypes::CustomSplashScreen);
				}
			}
		}

		GLaunch.PreInit.SlateRenderer = SlateRenderer;
	}
	else
#endif // !UE_SERVER
	{
		{
			SCOPED_BOOT_TIMING("LoadModulesForProject(ELoadingPhase::PostSplashScreen)");
			// Load up all modules that need to hook into the custom splash screen
			if (!UE::Projects::LoadModulesForPhase(ELoadingPhase::PostSplashScreen))
			{
				Context.RequestExit(TEXT("Failed to load the PostSplashScreen modules"), 1);
				return;
			}
		}
	}
}

static const UE::MainLoop::FStep GLaunchRenderingSteps[] =
{
	{ .Id = "Launch.HMDDevicePreInit", .Function = PreInitHMDDevice },
	{ .Id = "Launch.RHIInit", .Function = InitRHI },
	{ .Id = "Launch.PipelineStateCache", .Function = InitPipelineStateCache },
	{ .Id = "Launch.RenderUtils", .Function = InitRenderUtils },
	{ .Id = "Launch.ShaderCodeLibrary", .Function = InitShaderCodeLibrary },
#if WITH_ODSC
	{ .Id = "Launch.ODSCManager", .Function = CreateODSCManager },
#endif
	{ .Id = "Launch.ShaderCompilingManager", .Function = CreateShaderCompilingManager },
	{ .Id = "Launch.ShaderPermutationFlags", .Function = SetShaderPermutationFlags },
#if !UE_SERVER
	{ .Id = "Launch.RendererModule", .Function = LoadRendererModule },
#endif
	{ .Id = "Launch.ShaderTypes", .Function = InitShaderTypes },
	{ .Id = "Launch.GlobalShaders", .Function = LoadGlobalShaders },
	{ .Id = "Launch.MoviePlayer", .Function = CreateMoviePlayerStep },
	{ .Id = "Launch.PreLoadScreenManager", .Function = CreatePreLoadScreenManager },
#if PLATFORM_SUPPORTS_EARLY_MOVIE_PLAYBACK
	{ .Id = "Launch.RenderingThreadEarly", .Function = InitRenderingThreadEarly },
#endif
	{ .Id = "Launch.SlateRenderer", .Function = InitSlateRenderer },
};

#endif // WITH_ENGINE
