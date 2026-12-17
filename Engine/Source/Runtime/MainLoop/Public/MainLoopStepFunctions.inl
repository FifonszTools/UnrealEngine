// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The functions of the CoreUObject, project and application tables in MainLoopSteps.inl, which includes this file.
// The host compiles them because MainLoop depends on Core only.

#pragma once

#include "MainLoopCoreSteps.h"

#if UE_MAINLOOP_COREUOBJECT_STEPS

#include "HAL/PlatformFileManager.h"
#include "Internationalization/PackageLocalizationManager.h"
#include "Misc/DelayedAutoRegister.h"
#include "Serialization/AsyncPackageLoader.h"
#include "Serialization/BulkDataRegistry.h"
#include "UObject/PackageResourceManager.h"
#include "UObject/UObjectBase.h"
#include "UObject/UObjectGlobals.h"
#include "VerseVM/VVMVerse.h"
#if WITH_VERSE_VM
#include "VerseVM/VVMWriteBarrier.h"
#endif

namespace UE::MainLoop
{

static void LoadCoreUObjectModuleStep(FContext& Context)
{
#if WITH_VERSE_VM
	Context.Add<FAutoRTFMSettings>(Steps::AutoRTFM).RollbackWrite = ::Verse::RollbackAutoRTFMWrite;
#endif
	FPlatformFileManager::Get().InitializeNewAsyncIO();
	if (!LoadCoreUObjectModule())
	{
		Context.RequestExit(TEXT("Failed to load CoreUObject"), 1);
	}
}

static void InitCoreUObjectStep(FContext&)
{
	::Verse::StartupRuntime();
	// Needed to load any (non-script) packages.
	IPackageResourceManager::Initialize();
#if WITH_EDITOR
	IBulkDataRegistry::Initialize();
#endif
}

static void CloseUObjectRegistrationStep(FContext&)
{
	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::PreObjectSystemReady);
	CloseUObjectRegistration();
	FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::ObjectSystemReady);
#if !defined(USE_LOCALIZED_PACKAGE_CACHE) || USE_LOCALIZED_PACKAGE_CACHE
	FPackageLocalizationManager::Get().InitializeFromDefaultCache();
#endif
}

static void UpdateAsyncLoadingStep(FContext&)
{
	// The step has no init step, so it also runs when startup stopped before the package loader was created.
	if (GetLoaderType() == ELoaderType::NotInitialized)
	{
		return;
	}
	// The time limit UGameEngine::Tick gives StaticTick, which only calls this. UEngine::Tick's own limit comes from the
	// worlds' streaming budget, which a program without an engine does not have.
	ProcessAsyncLoading(true, !!GAsyncLoadingUseFullTimeLimit, GAsyncLoadingTimeLimit / 1000.0);
}

static void ExitCoreUObjectStep(FContext&)
{
	::Verse::ShutdownRuntime();
#if WITH_EDITOR
	IBulkDataRegistry::Shutdown();
#endif
	IPackageResourceManager::Shutdown();
}

} // namespace UE::MainLoop

#endif // UE_MAINLOOP_COREUOBJECT_STEPS

#if UE_MAINLOOP_PROJECT_STEPS

#include "HAL/PlatformFileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/CommandLine.h"
#include "Misc/CommandLineStartup.h"
#include "ProjectStartup.h"

namespace UE::MainLoop
{

static void SetProjectStep(FContext& Context)
{
	FString ProjectFilePath;
	FString ProjectName;
	UE::CommandLine::ParseProject(*Context.CommandLine, ProjectFilePath, ProjectName);
	UE::Projects::SetStartupProject(ProjectFilePath, ProjectName);
}

static void LoadProjectStep(FContext& Context)
{
	TArray<FString> Tokens = UE::CommandLine::Tokenize(*Context.CommandLine, false);
	TArray<FString> QuotedTokens = UE::CommandLine::Tokenize(*Context.CommandLine, true);
	const UE::Projects::EProjectToken Token = UE::Projects::ExtractProjectToken(Tokens, QuotedTokens);
	if (Token != UE::Projects::EProjectToken::None)
	{
		UE::Projects::ApplyProjectToken(Token, Tokens, QuotedTokens);
		Context.CommandLine = FCommandLine::Get();
	}
	FPlatformFileManager::Get().InitializeAfterProjectFilePath();

	if (!UE::Projects::LoadStartupProject())
	{
		Context.RequestExit(TEXT("The project file is not valid"), 1);
	}
}

static void DiscoverPluginsStep(FContext&)
{
	// The plugin manager finds the plugins when it is created.
	IPluginManager::Get();
}

static void ConfigurePluginsStep(FContext& Context)
{
	if (!IPluginManager::Get().ConfigureEnabledPlugins())
	{
		Context.RequestExit(TEXT("A required plugin is missing or cannot be enabled"), 1);
	}
}

template <ELoadingPhase::Type Phase>
static void LoadPhaseStep(FContext& Context)
{
	if (!UE::Projects::LoadModulesForPhase(Phase))
	{
		Context.RequestExit(TEXT("A project or plugin module failed to load"), 1);
	}
}

} // namespace UE::MainLoop

#endif // UE_MAINLOOP_PROJECT_STEPS

#if UE_MAINLOOP_APPLICATION_STEPS

#include "CoreGlobals.h"
#include "HAL/PlatformApplicationMisc.h"
#include "Misc/OutputDeviceConsole.h"
#include "Templates/UniquePtr.h"

namespace UE::MainLoop
{

static void PublishOutputDevicesStep(FContext& Context)
{
	FOutputDeviceSettings& Devices = Context.Add<FOutputDeviceSettings>(Steps::Platform);
	Devices.Error = FPlatformApplicationMisc::GetErrorOutputDevice();
	Devices.Warn = FPlatformApplicationMisc::GetFeedbackContext();
}

static void InitApplicationStep(FContext&)
{
	FPlatformApplicationMisc::PreInit();
}

static void InitLogConsoleStep(FContext& Context)
{
	GLogConsole = Context.Add<TUniquePtr<FOutputDeviceConsole>>(Steps::LogConsole, FPlatformApplicationMisc::CreateConsoleOutputDevice()).Get();
}

static void ExitLogConsoleStep(FContext&)
{
	GLogConsole = nullptr;
}

static void InitLogConsoleSettingsStep(FContext& Context)
{
	if (GLogConsole)
	{
		GLogConsole->SetIniFilename(*GGameIni);
		if (Context.HasParam(TEXT("LOG")))
		{
			GLogConsole->Show(true);
		}
	}
}

static void InitApplicationInitStep(FContext&)
{
	FPlatformApplicationMisc::Init();
}

static void ExitApplicationStep(FContext&)
{
	FPlatformApplicationMisc::TearDown();
}

static void PostInitApplicationStep(FContext&)
{
	FPlatformApplicationMisc::PostInit();
}

} // namespace UE::MainLoop

#endif // UE_MAINLOOP_APPLICATION_STEPS
