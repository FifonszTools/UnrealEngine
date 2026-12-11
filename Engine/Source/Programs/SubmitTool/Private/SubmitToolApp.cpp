// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubmitToolApp.h"
#include "CoreMinimal.h"
#include "SubmitToolCoreUtils.h"
#include "Models/SubmitToolUserPrefs.h"
#include "Logic/ConfigServiceClient.h"
#include "Logic/Services/SourceControl/SubmitToolPerforce.h"
#include "Lore/LoreRuntime.h"
#include "Lore/LoreWorkspace.h"
#include "Lore/SubmitToolLore.h"
#include "Logging/SubmitToolOutputLogHistory.h"

#include "GenericPlatform/GenericPlatformMisc.h"
#include "RequiredProgramMainCPPInclude.h"
#include "StandaloneRenderer.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Stats/StatsSystem.h"

#include "CommandLine/CmdLineParameters.h"

#include "View/SubmitToolWindow.h"
#include "View/SubmitToolStyle.h"
#include "View/SubmitToolCommandHandler.h"
#include "View/SubmitToolMenu.h"

#include "Models/ModelInterface.h"
#include "Dom/JsonObject.h"
#include "HeadlessEventStream.h"
#include "HeadlessJiraLogin.h"
#include "HeadlessUpdate.h"
#include "HeadlessValidate.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformApplicationMisc.h"
#include "HttpModule.h"

#include "Parameters/SubmitToolParameters.h"
#include "Parameters/SubmitToolParametersBuilder.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include "Logic/Services/Interfaces/ITelemetryService.h"
#include "Telemetry/NullTelemetry.h"
#include "Telemetry/StandAloneTelemetry.h"
#include "Telemetry/SubmitToolStudioTelemetry.h"
#include "Internationalization/Regex.h"
#include "Version/AppVersion.h"

#include "Configuration/Configuration.h"
#include "Containers/Ticker.h"
#include "GenericPlatform/GenericWindow.h"
#include "SubmitToolStatusTracker.h"
#include "Utils/SubmitToolInstanceRegistry.h"
#include "Widgets/SWindow.h"

#if !UE_BUILD_SHIPPING
#include "Tests/RPCLibrary.h"

#include "Logging/LogScopedVerbosityOverride.h"
#endif // !UE_BUILD_SHIPPING

IMPLEMENT_APPLICATION(SubmitTool, "SubmitTool");

#define LOCTEXT_NAMESPACE "SubmitTool"

class FSlateUI
{
public:
	FSlateUI(FModelInterface* InModelInterface)
		: ModelInterface(InModelInterface)
		, Window(ModelInterface)
		, MainDockTab(SNew(SDockTab))
		, CommandList(MakeShared<FUICommandList>())
	{ }
	void Build(FSubmitToolUserPrefs* UserPrefs, TSharedPtr<FSubmitToolOutputLogHistory> InLogHistory);
	TSharedPtr<SWindow> GetMainWindow() const
	{
		return Tab.IsValid() ? Tab->GetParentWindow() : nullptr;
	}

private:

	FModelInterface* ModelInterface;
	FSubmitToolCommandHandler CommandHandler;
	SubmitToolWindow Window;
	TSharedRef<SDockTab> MainDockTab;
	TSharedRef<FUICommandList> CommandList;
	TSharedPtr<FTabManager> TabManager;
	TSharedPtr<SWidget> MenuWidget;
	TSharedPtr<SDockTab> Tab;
};

/** Keeps one SubmitTool window per changelist when the user pref bReuseOpenReview is on. */
class FSubmitToolInstanceGuard
{
public:
	/** bInAllowForward is false for launches whose own arguments must take effect (-from-editor, -enablelocks): they keep their own window but still register it. */
	FSubmitToolInstanceGuard(FString InServer, FString InClient, const FString& InChangelist, bool bInAllowForward);
	~FSubmitToolInstanceGuard();

	FSubmitToolInstanceGuard(const FSubmitToolInstanceGuard&) = delete;
	FSubmitToolInstanceGuard& operator=(const FSubmitToolInstanceGuard&) = delete;

	/** True when another live instance owns this changelist and its window was brought to the front; the caller then exits. Otherwise claims the changelist for this process. Always false when forwarding is not allowed. */
	bool ForwardToOpenInstance();
	/** Records this instance's window and numeric changelist once both exist; the changelist can arrive late with -cl=default. */
	void StartTracking(TWeakPtr<SWindow> InWindow, TFunction<FString()> InGetChangelist);

private:
	bool TickTracking(float InDeltaTime);

	FSubmitToolInstanceRegistry Registry;
	FString Server;
	FString Client;
	FString Key;
	uint32 ProcessId = 0;
	bool bAllowForward = true;
	bool bRegistered = false;
	bool bLoggedRegisterFailure = false;
	TWeakPtr<SWindow> Window;
	TFunction<FString()> GetChangelist;
	FTSTicker::FDelegateHandle TickHandle;
};

FSubmitToolInstanceGuard::FSubmitToolInstanceGuard(FString InServer, FString InClient, const FString& InChangelist, bool bInAllowForward)
	: Registry(FSubmitToolInstanceRegistry::GetDefaultFilePath())
	, Server(MoveTemp(InServer))
	, Client(MoveTemp(InClient))
	, ProcessId(FPlatformProcess::GetCurrentProcessId())
	, bAllowForward(bInAllowForward)
{
	Key = FSubmitToolInstanceRegistry::MakeKey(Server, Client, InChangelist);
}

FSubmitToolInstanceGuard::~FSubmitToolInstanceGuard()
{
	FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
	if (bRegistered)
	{
		Registry.Unregister(ProcessId);
	}
}

bool FSubmitToolInstanceGuard::ForwardToOpenInstance()
{
	if (!bAllowForward)
	{
		// Still registered, so a later P4V launch for this changelist focuses this window.
		if (!Key.IsEmpty())
		{
			Registry.Register({ Key, ProcessId, 0 });
			bRegistered = true;
		}
		UE_LOGF(LogSubmitTool, Log, "Launched from the editor or with -enablelocks; opening a separate SubmitTool window even if this changelist is already open.");
		return false;
	}

	if (Key.IsEmpty())
	{
		return false;
	}

	TOptional<FSubmitToolInstanceEntry> Found = Registry.FindOrClaim(Key, ProcessId);
	if (!Found.IsSet())
	{
		bRegistered = true;
		return false;
	}

	// The owner claimed the changelist but has no window yet; wait for it rather than open a second one.
	// The wait is bounded on purpose: the owner can hang or fail before it shows a window, and this process
	// has no UI yet. After the timeout a second window is the lesser problem than a launch that never appears.
	constexpr double PendingWaitSeconds = 15.0;
	const double WaitStart = FPlatformTime::Seconds();
	while (Found.IsSet() && Found->WindowHandle == 0 && FPlatformTime::Seconds() - WaitStart < PendingWaitSeconds)
	{
		FPlatformProcess::Sleep(0.25f);
		Found = Registry.Find(Key, ProcessId);
	}

	if (Found.IsSet() && Found->WindowHandle != 0 && FSubmitToolInstanceRegistry::BringToFront(*Found))
	{
		UE_LOGF(LogSubmitTool, Log, "Changelist %ls is already open in SubmitTool (process %u); brought its window to the front.", *Key, Found->ProcessId);
		return true;
	}

	Registry.Register({ Key, ProcessId, 0 });
	bRegistered = true;
	UE_LOGF(LogSubmitTool, Log, "No open SubmitTool window was found for changelist %ls; starting normally.", *Key);
	return false;
}

void FSubmitToolInstanceGuard::StartTracking(TWeakPtr<SWindow> InWindow, TFunction<FString()> InGetChangelist)
{
	Window = MoveTemp(InWindow);
	GetChangelist = MoveTemp(InGetChangelist);
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FSubmitToolInstanceGuard::TickTracking), 0.5f);
}

bool FSubmitToolInstanceGuard::TickTracking(float InDeltaTime)
{
	if (IsEngineExitRequested())
	{
		return false;
	}

	uint64 WindowHandle = 0;
	if (const TSharedPtr<SWindow> PinnedWindow = Window.Pin())
	{
		if (const TSharedPtr<FGenericWindow> NativeWindow = PinnedWindow->GetNativeWindow())
		{
			WindowHandle = static_cast<uint64>(reinterpret_cast<UPTRINT>(NativeWindow->GetOSWindowHandle()));
		}
	}

	const FString NewKey = FSubmitToolInstanceRegistry::MakeKey(Server, Client, GetChangelist ? GetChangelist() : FString());
	if (WindowHandle == 0 || NewKey.IsEmpty())
	{
		return true;
	}

	// A -cl=default launch only learns its changelist number here. It registers without checking for another
	// instance of the same changelist: the changelist did not exist at startup, and closing an open window
	// now would lose the user's work. A duplicate entry is harmless, because a later launch focuses either live window.
	Key = NewKey;
	bRegistered = true;
	if (!Registry.Register({ Key, ProcessId, WindowHandle }))
	{
		UE_CLOGF(!bLoggedRegisterFailure, LogSubmitTool, Warning, "Could not record the SubmitTool window for changelist %ls; retrying.", *Key);
		bLoggedRegisterFailure = true;
		return true;
	}
	return false;
}

static TUniquePtr<FSubmitToolInstanceGuard> MakeInstanceGuard(const FSubmitToolUserPrefs& InUserPrefs, bool bInHeadlessValidate)
{
	const FCmdLineParameters& CmdLineParameters = FCmdLineParameters::Get();
	if (!FSubmitToolInstanceRegistry::IsSupported()
		|| !InUserPrefs.bReuseOpenReview
		|| bInHeadlessValidate
		|| CmdLineParameters.Contains(FSubmitToolCmdLine::TestMode)
		|| CmdLineParameters.Contains(FSubmitToolCmdLine::AutoSubmit))
	{
		return nullptr;
	}

	FString Server;
	FString Client;
	FString Changelist;
	CmdLineParameters.GetValue(FSubmitToolCmdLine::P4Server, Server);
	CmdLineParameters.GetValue(FSubmitToolCmdLine::P4Client, Client);
	CmdLineParameters.GetValue(FSubmitToolCmdLine::P4ChangeList, Changelist);
	// A forwarded launch would drop its own arguments: the editor watches the process it launched, and -enablelocks lockdown IDs apply only to this process.
	FString EnableLocks;
	CmdLineParameters.GetValue(FSubmitToolCmdLine::EnableLocks, EnableLocks);
	const bool bAllowForward = !CmdLineParameters.Contains(FSubmitToolCmdLine::EditorFlag) && EnableLocks.TrimStartAndEnd().IsEmpty();
	return MakeUnique<FSubmitToolInstanceGuard>(MoveTemp(Server), MoveTemp(Client), Changelist, bAllowForward);
}

static void ShutdownSubmitTool()
{
	if (FSlateApplication::IsInitialized())
	{
		FSlateApplication::Shutdown();
	}
	
	// The model and its Lore tasks are gone by now.
	FLoreRuntime::Shutdown();

	FEngineLoop::AppPreExit();
	FModuleManager::Get().UnloadModulesAtShutdown();
	FEngineLoop::AppExit();
}

TUniquePtr<FSlateUI> MakeSlateUI(FModelInterface* ModelInterface)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(MakeSlateUI);
	return MakeUnique<FSlateUI>(ModelInterface);
}

void FSlateUI::Build(FSubmitToolUserPrefs* UserPrefs, TSharedPtr<FSubmitToolOutputLogHistory> InLogHistory)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(BuildSlateUI);

	// Build the slate UI for the program window
	TabManager = FGlobalTabmanager::Get()->NewTabManager(MainDockTab);
	// set the application name; the provider is part of it, so a launch on the wrong source control is visible at once
	FGlobalTabmanager::Get()->SetApplicationTitle(FText::Format(LOCTEXT("AppTitleWithProvider", "SubmitTool - {0}"),
		FText::FromString(FSubmitToolProviderSelector::Describe(FCmdLineParameters::Get().GetProviderSelection()))));
	TabManager->SetCanDoDragOperation(false);

	// set the main menu commands and interface
	CommandHandler.AddToCommandList(ModelInterface, CommandList);

	FMenuBarBuilder MenuBarBuilder = FMenuBarBuilder(CommandList);
	MenuBarBuilder.AddPullDownMenu(LOCTEXT("MainMenu", "Main Menu"), LOCTEXT("OpensMainMenu", "Opens Main Menu"), FNewMenuDelegate::CreateStatic(&FSubmitToolMenu::FillMainMenuEntries));
#if !UE_BUILD_SHIPPING
	MenuBarBuilder.AddPullDownMenu(LOCTEXT("Debug Tools", "Debug"), LOCTEXT("OpensDebugMenu", "Opens Debug Menu"), FNewMenuDelegate::CreateStatic(&FSubmitToolMenu::FillDebugMenuEntries));
#endif

	MenuWidget = MenuBarBuilder.MakeWidget();
	TabManager->SetAllowWindowMenuBar(true);
	TabManager->SetMenuMultiBox(MenuBarBuilder.GetMultiBox(), MenuWidget);

	FName TabName = FName("Submit Tool");

	TabManager->RegisterTabSpawner(TabName, FOnSpawnTab::CreateLambda([&Window = Window, InLogHistory](const FSpawnTabArgs& SpawnArgs) mutable { return Window.BuildMainTab(SpawnArgs.GetOwnerWindow(), MoveTemp(InLogHistory)); }));
	TabManager->RegisterDefaultTabWindowSize(TabName, FVector2D(1024, 600));

	Tab = TabManager->TryInvokeTab(TabName);
	FWindowSizeLimits WindowLimits;
	WindowLimits.SetMinWidth(600);
	WindowLimits.SetMinHeight(400);
	Tab->GetParentWindow()->SetSizeLimits(WindowLimits);

	if(!UserPrefs->WindowPosition.IsZero())
	{
		FDisplayMetrics DisplayMetrics;
		FSlateApplicationBase::Get().GetCachedDisplayMetrics(DisplayMetrics);
		const FPlatformRect& VirtualDisplayRect = DisplayMetrics.VirtualDisplayRect;

		if(UserPrefs->WindowPosition.X >= VirtualDisplayRect.Left &&
			UserPrefs->WindowPosition.X < VirtualDisplayRect.Right &&
			UserPrefs->WindowPosition.Y >= VirtualDisplayRect.Top &&
			UserPrefs->WindowPosition.Y < VirtualDisplayRect.Bottom)
		{
			Tab->GetParentWindow()->MoveWindowTo(FVector2f(UserPrefs->WindowPosition));
		}
	}

	if(!UserPrefs->WindowSize.IsZero())
	{
		Tab->GetParentWindow()->Resize(FVector2f(UserPrefs->WindowSize));
	}
	else
	{
		Tab->GetParentWindow()->Resize(FDeprecateSlateVector2D(1024, 768));
	}

	if (UserPrefs->bWindowMaximized)
	{
		Tab->GetParentWindow()->Maximize();
	}

#if PLATFORM_MAC
	// Otherwise, launches from P4V leave the window behind it.
	FMacPlatformApplicationMisc::ActivateApplication();
#endif
}

static TSharedRef<ITelemetryService> CreateTelemetryService(const FTelemetryParameters& InParams, const FString& InStreamName, const FString& InProviderName)
{
	if (!InParams.RegexStreamAllowlist.IsEmpty())
	{
		FRegexPattern Pattern(InParams.RegexStreamAllowlist, ERegexPatternFlags::CaseInsensitive);
		FRegexMatcher Matcher(Pattern, InStreamName);
		if (!Matcher.FindNext())
		{
			UE_LOGF(LogSubmitToolDebug, Log, "Telemetry is off: stream '%ls' is not in the allowlist.", *InStreamName);
			return MakeShared<FNullTelemetry>();
		}
	}

	TArray<FAnalyticsEventAttribute> SessionAttributes = MakeAnalyticsEventAttributeArray(TEXT("SourceControlProvider"), InProviderName);

	if (InParams.Instance.Equals(TEXT("StandAlone"), ESearchCase::IgnoreCase) && !InParams.Url.IsEmpty())
	{
		return MakeShared<FStandAloneTelemetry>(InParams.Url, FGuid::NewGuid(), MoveTemp(SessionAttributes));
	}

	if (InParams.Instance.Equals(TEXT("StudioTelemetry"), ESearchCase::IgnoreCase))
	{
		return MakeShared<FSubmitToolStudioTelemetry>(MoveTemp(SessionAttributes));
	}

	return MakeShared<FNullTelemetry>();
}

// Sent in every mode, so the startup time with the service off is the baseline.
static void SendConfigServiceTelemetry(const ITelemetryService& InTelemetryService, const FConfigServiceOutcome& InOutcome)
{
	InTelemetryService.CustomEvent(TEXT("SubmitTool.StandAlone.ConfigService"), MakeAnalyticsEventAttributeArray(
		TEXT("Version"), FAppVersion::GetVersion(),
		TEXT("Channel"), InOutcome.Channel,
		TEXT("Provider"), InOutcome.Provider,
		TEXT("Platform"), InOutcome.Platform,
		TEXT("Rollout"), FConfigServiceClient::RolloutToString(InOutcome.Rollout),
		TEXT("StreamRollout"), FConfigServiceClient::RolloutToString(InOutcome.StreamRollout),
		TEXT("Source"), FConfigServiceClient::SourceToString(InOutcome.Source),
		TEXT("Status"), InOutcome.Status,
		TEXT("ETag8"), InOutcome.ETag8,
		TEXT("Generation"), InOutcome.Generation,
		TEXT("StreamReason"), InOutcome.StreamReason,
		TEXT("StreamHint"), InOutcome.StreamHintSource,
		TEXT("StreamVerified"), InOutcome.bStreamVerified,
		TEXT("LastGoodAgeHours"), InOutcome.LastGoodAgeHours,
		TEXT("RequestCount"), InOutcome.RequestCount,
		TEXT("MismatchCount"), InOutcome.MismatchCount,
		TEXT("ConfigPhaseMs"), InOutcome.PhaseMs));
}

static FConfigServiceEnvironment MakeConfigServiceEnvironment(ESubmitToolProvider InProvider, const FString& InRootDir)
{
	FConfigServiceEnvironment Environment;
	Environment.RootDir = InRootDir;
	Environment.CacheDir = FPaths::Combine(FSubmitToolCoreUtils::GetLocalAppDataPath(), TEXT("SubmitTool"), TEXT("ConfigService"));
	// The file FUpdateService reads the DeployId from.
	Environment.DeployIdFile = FConfiguration::Substitute(TEXT("$(SubmitToolConfigDir)DeployId.ini"));
	Environment.Version = FAppVersion::GetVersion();
	FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::P4Client, Environment.ClientName);
	FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::ConfigStream, Environment.StreamOverride);
	FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::ConfigChannel, Environment.ChannelOverride);
	Environment.Provider = InProvider;
	return Environment;
}

/** InBeforeDispose runs once the loop ends, while the model still holds the run's final state. */
static int32 EngineLoop(FModelInterface* ModelInterface, TFunctionRef<void()> InBeforeDispose)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(EngineLoop);

	double DeltaTime = 0.0;
	double LastTime = FPlatformTime::Seconds();
	const float IdealFrameTime = 1.0f / 60;
	const float BackgroundFrameTime = 1.0f / 4;

	// SubmitTool never calls FEngineLoop::Init()/Exit(), so nothing else sets GIsRunning.
	// UExternalRpcRegistry strands inbound RPCs until it goes true.
	GIsRunning = true;

	// Loop the engine
	while (!IsEngineExitRequested())
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Tick);

		BeginExitIfRequested();

		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		FTSTicker::GetCoreTicker().Tick(DeltaTime);
		FSlateApplication::Get().PumpMessages();
		FSlateApplication::Get().Tick();

		const float FrameTime = !FPlatformApplicationMisc::IsThisApplicationForeground() && (FPlatformTime::Seconds() - FSlateApplication::Get().GetLastUserInteractionTime()) > 5 ? BackgroundFrameTime : IdealFrameTime;
		FPlatformProcess::Sleep(FMath::Max<float>(0.f, FrameTime - static_cast<float>(FPlatformTime::Seconds() - LastTime)));

		DeltaTime = FPlatformTime::Seconds() - LastTime;
		LastTime = FPlatformTime::Seconds();

		UE::Stats::FStats::AdvanceFrame(false);
		FCoreDelegates::OnEndFrame.Broadcast();

		GFrameCounter++;
	}

	InBeforeDispose();
	// Outside the loop so it still runs when exit was requested before the first iteration.
	if (TSharedPtr<ITelemetryService> TelemetryService = ModelInterface->GetServiceProvider()->GetService<ITelemetryService>())
	{
		TelemetryService->Exit();
	}
	ModelInterface->Dispose();
	ModelInterface->WaitForSCCDrain();

	GIsRunning = false;
	// The GUI has no machine exit-code contract; only the headless modes carry a verdict code.
	return 0;
}

int RunSubmitTool(const TCHAR* CommandLine)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(RunSubmitTool);
	FTaskTagScope TaskTagScope(ETaskTag::EGameThread);

	FPlatformOutputDevices::SetupOutputDevices();
	TSharedPtr<FSubmitToolOutputLogHistory> LogHistory = MakeShared<FSubmitToolOutputLogHistory>();

	// Read before the reset: it is the default for -root-dir.
	const FString LaunchDirectory = FPlatformProcess::GetCurrentWorkingDirectory();

	// need to make sure the cwd is correct before doing anything else
	FPlatformProcess::SetCurrentWorkingDirectoryToBaseDir();

	// setup command line
	FSubmitToolProviderSelector::SetLoreSupportedInBuild(FLoreRuntime::IsCompiledIn());
	const FCmdLineParameters& CmdLineParameters = FCmdLineParameters::Get();
	CommandLine = CmdLineParameters.InitializeParameters(LaunchDirectory);

	// start up the main loop
	GEngineLoop.PreInit(CommandLine);

#if !UE_BUILD_SHIPPING
	if (FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::TestMode))
	{
		// silence most logging in test mode except fatal errors
		LogSubmitToolP4Debug.SetVerbosity(ELogVerbosity::Fatal);
		LogSubmitToolDebug.SetVerbosity(ELogVerbosity::Fatal);
		LogSubmitTool.SetVerbosity(ELogVerbosity::Fatal);
		LogValidators.SetVerbosity(ELogVerbosity::Fatal);
		LogValidatorsResult.SetVerbosity(ELogVerbosity::Fatal);
	}
#endif // !UE_BUILD_SHIPPING

	// ensure that the backlog is enabled
	if(GLog)
	{
		GLog->EnableBacklog(true);
	}

	UE_LOGF(LogSubmitToolDebug, Log, "%ls", CommandLine);

	if(!CmdLineParameters.ValidateParameters())
	{
		UE_LOGF(LogSubmitTool, Error, "Command line is not valid");
		CmdLineParameters.LogParameters();

		// Headless-only flags mean a script or agent is the caller. Without -validate (often the missing flag
		// itself) we would open a GUI nobody can close and never exit, so fail fast before any UI exists.
		const bool bHeadlessCaller =
			CmdLineParameters.Contains(FSubmitToolCmdLine::Validate)
			|| CmdLineParameters.Contains(FSubmitToolCmdLine::Update)
			|| CmdLineParameters.Contains(FSubmitToolCmdLine::JiraLogin)
			|| CmdLineParameters.Contains(FSubmitToolCmdLine::AcceptFailed)
			|| CmdLineParameters.Contains(FSubmitToolCmdLine::AcceptIncompatibleFiles)
			|| CmdLineParameters.Contains(FSubmitToolCmdLine::EventsFile)
			|| CmdLineParameters.Contains(FSubmitToolCmdLine::Timeout);
		if (bHeadlessCaller)
		{
			UE_LOGF(LogSubmitTool, Error, "Exiting with code %d: invalid command line for a headless run.", static_cast<int32>(EValidateExitCode::SessionError));

			// The events file is documented as replaced each run with an authoritative verdict, so replace it here
			// too: otherwise a previous run's success would still be sitting there. Mode follows the dispatch order below.
			FString EventsFilePath;
			if (CmdLineParameters.GetValue(FSubmitToolCmdLine::EventsFile, EventsFilePath) && !EventsFilePath.IsEmpty())
			{
				const bool bJiraLogin = CmdLineParameters.Contains(FSubmitToolCmdLine::JiraLogin);
				const bool bUpdate = !bJiraLogin && CmdLineParameters.Contains(FSubmitToolCmdLine::Update);
				const TCHAR* Mode = bJiraLogin ? TEXT("jira_login") : bUpdate ? TEXT("update") : TEXT("validate");
				const TCHAR* Verdict = bJiraLogin ? TEXT("CANNOT_LOGIN") : bUpdate ? TEXT("CANNOT_UPDATE") : TEXT("SESSION_ERRORED");
				const int32 InvalidExitCode = static_cast<int32>(EValidateExitCode::SessionError);
				const FString Reason = TEXT("Command line is not valid.");

				FHeadlessEventStream EventStream(EventsFilePath);
				{
					TSharedRef<FJsonObject> Event = FHeadlessEventStream::MakeEvent(TEXT("session_start"));
					Event->SetNumberField(TEXT("schema_version"), 1);
					Event->SetStringField(TEXT("tool"), TEXT("SubmitTool"));
					Event->SetStringField(TEXT("mode"), Mode);
					EventStream.Emit(Event);
				}
				{
					TSharedRef<FJsonObject> Event = FHeadlessEventStream::MakeEvent(TEXT("result"));
					Event->SetNumberField(TEXT("schema_version"), 1);
					Event->SetStringField(TEXT("verdict"), Verdict);
					Event->SetNumberField(TEXT("exit_code"), InvalidExitCode);
					if (!bJiraLogin && !bUpdate)
					{
						// Part of every validate-mode result event; nothing was validated, so the CL is not submittable.
						Event->SetBoolField(TEXT("submittable"), false);
					}
					Event->SetStringField(TEXT("reason"), Reason);
					Event->SetStringField(TEXT("summary"), FString::Printf(TEXT("%ls (exit %d): %ls"), Verdict, InvalidExitCode, *Reason));
					EventStream.Emit(Event);
				}
			}

			if (GLog)
			{
				GLog->Flush();
			}
			// Without an exit request, a check fails during static destruction and the exit code becomes 777006.
			RequestEngineExit(TEXT("SubmitTool: invalid command line for a headless run"));
			ShutdownSubmitTool();
			return static_cast<int32>(EValidateExitCode::SessionError);
		}

		// Interactive launch: keep the Errored window so the user sees what is wrong.
		FModelInterface::SetErrorState();
	}

	// Make sure all UObject classes are registered and default properties have been initialized
	ProcessNewlyLoadedUObjects();

	// Tell the module manager it may now process newly-loaded UObjects when new C++ modules are loaded
	FModuleManager::Get().StartProcessingNewlyLoadedObjects();

	// Load optional restricted module if present, silently no-ops if not found
	FModuleManager::Get().LoadModule(TEXT("SubmitToolRestricted"));

	// initialize the configuration system
	FConfiguration::Init();

	// -validate runs headless with no Slate app; its exit code returns up to the platform main.
	const bool bHeadlessValidate = FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::Validate);
	int32 ExitCode = 0;

	UE_LOGF(LogSubmitTool, Log, "Version %ls", *FAppVersion::GetVersion());

	TSharedPtr<ITelemetryService> TelemetryService;
	if (FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::JiraLogin))
	{
		ExitCode = HeadlessJiraLoginLoop();
	}
	else if (FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::Update))
	{
		ExitCode = HeadlessUpdateLoop();
	}
	else
	// App Scope
	{
		// Load the user prefs before starting the initialize task: it creates the validators, and their Activate() reads FSubmitToolUserPrefs::Get().
		// Loading them after the launch let the task win the race on a slow prefs load and dereference a null instance.
		TUniquePtr<FSubmitToolUserPrefs> UserPrefs = FSubmitToolUserPrefs::Initialize(GetUserPrefsPath());

		// One window per changelist: hand the launch to the open window before syncing config or building the UI.
		TUniquePtr<FSubmitToolInstanceGuard> InstanceGuard = MakeInstanceGuard(*UserPrefs, bHeadlessValidate);
		if (InstanceGuard.IsValid() && InstanceGuard->ForwardToOpenInstance())
		{
			InstanceGuard.Reset();
			FSubmitToolUserPrefs::DiscardWithoutSaving(MoveTemp(UserPrefs));
			// Without an exit request, a check fails during static destruction and the exit code becomes 777006.
			RequestEngineExit(TEXT("SubmitTool: changelist already open in another instance"));
			ShutdownSubmitTool();
			return 0;
		}

		// Sync up the config as early as possible
		UE::Tasks::TTask<TUniquePtr<FModelInterface>> InitializeTask = SyncConfigAndInitializeModelInterface();

		// allow running multiple parallel instances of UAT
		FPlatformMisc::SetEnvironmentVar(TEXT("uebp_UATMutexNoWait"), TEXT("1"));
		UE_LOGF(LogSubmitToolDebug, Log, "Set environment variable uebp_UATMutexNoWait=1 to allow running multiple parallel instances of UAT.");

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolApp::InitializeUI);
			if (!bHeadlessValidate)
			{
				// crank up a normal Slate application using the platform's standalone renderer while the sync is in progress
				FSlateApplication::InitializeAsStandaloneApplication(GetStandardStandaloneRenderer());
				FAppStyle::SetAppStyleSet(FSubmitToolStyle::Get());
				FSlateApplication::InitHighDPI(true);
			}
			else
			{
				// SWidget constructors resolve their style from FAppStyle at construction time; with no
				// style set registered that is a null GetWidgetStyle deref.
				FSlateApplication::InitializeCoreStyle();
			}
		}

		// Wait for the sync since everything else needs the config.
		TUniquePtr<FModelInterface> ModelInterface = MoveTemp(InitializeTask.GetResult());

		// Declared after the model so it is destroyed first: it holds a reference to the model.
		FSubmitToolStatusTracker::DeleteStaleFiles();
		FSubmitToolStatusTracker StatusTracker(*ModelInterface, FSubmitToolStatusTracker::GetFilePath(), bHeadlessValidate);

		// Build the slate ui
		TUniquePtr<FSlateUI> SlateUI;
		if (!bHeadlessValidate)
		{
			SlateUI = MakeSlateUI(ModelInterface.Get());
			SlateUI->Build(UserPrefs.Get(), MoveTemp(LogHistory));
			// The window handle is written now: the startup steps below can hold the game thread for seconds before the first tick.
			StatusTracker.Refresh();

			if (InstanceGuard.IsValid())
			{
				InstanceGuard->StartTracking(SlateUI->GetMainWindow(), [Model = ModelInterface.Get()]() { return Model->GetCLID(); });
			}
		}
		else
		{
			LogHistory.Reset();
		}

		// Test mode, attach to debugger, only non-shipping
#if !UE_BUILD_SHIPPING
		if (FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::WaitForDebugger))
		{
			int MaxWaitSeconds = 300;
			while (!FPlatformMisc::IsDebuggerPresent() && MaxWaitSeconds > 0)
			{
				MaxWaitSeconds--;
				FPlatformProcess::Sleep(1.f);
			}
			UE_DEBUG_BREAK();
		}

		if (FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::TestMode))
		{
			USubmitToolRPCLibrary* RPCLibrary = NewObject<USubmitToolRPCLibrary>();
			RPCLibrary->SetModelInterface(ModelInterface.Get());
			RPCLibrary->RegisterLibraryRPCs();
		}
#endif

		// record that the application has started
		// do this after initializing UI to give ISTSourceControlService time to populate GetCurrentStreamName

		const TSharedPtr<ISTSourceControlService> TelemetrySourceControl = ModelInterface->GetServiceProvider()->GetService<ISTSourceControlService>();
		FString StreamName = TelemetrySourceControl->GetCurrentStreamName();
		// A Lore branch name says nothing to a stream allowlist: use the stream its official branch mirrors.
		constexpr double TelemetryOfficialBranchWaitSeconds = 10.0;
		const FLoreOfficialBranch TelemetryOfficial = ModelInterface->WaitForLoreOfficialBranch(TelemetryOfficialBranchWaitSeconds);
		if (!TelemetryOfficial.Stream.IsEmpty())
		{
			StreamName = TelemetryOfficial.Stream;
		}
		TelemetryService = CreateTelemetryService(ModelInterface->GetParameters().Telemetry, StreamName, TelemetrySourceControl->GetProviderName());
		TelemetryService->Start(StreamName);
		SendConfigServiceTelemetry(*TelemetryService, ModelInterface->GetParameters().ConfigServiceOutcome);
		ModelInterface->GetServiceProvider()->RegisterService<ITelemetryService>(TelemetryService.ToSharedRef());

		// Tick the application until shutdown; both loops return the process exit code.
		if (bHeadlessValidate)
		{
			// The final state is written before the model is disposed, which resets the validators, and before the forced
			// exit, which skips the code after the loop on Linux and Mac. The call after the loop covers an early return.
			ExitCode = HeadlessValidateLoop(ModelInterface.Get(), [&StatusTracker](int32 InExitCode) { StatusTracker.Finish(InExitCode); });
			StatusTracker.Finish(ExitCode);
		}
		else
		{
			ExitCode = EngineLoop(ModelInterface.Get(), [&StatusTracker]() { StatusTracker.Finish(); });
			StatusTracker.Finish();
		}
	}

	// Make sure Telemetry service is the last one to be destroyed to prevent destructor race conditions
	if (TelemetryService != nullptr)
	{
		// HeadlessValidateLoop already flushed; a second BlockFlush waits out its full timeout.
		if (!bHeadlessValidate)
		{
			// Ensure all the telemetry events are flushed before unloading modules
			TRACE_CPUPROFILER_EVENT_SCOPE(FlushTelemetry);
			TelemetryService->BlockFlush(5.f);
		}
		TelemetryService = nullptr;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(Shutdown);
	ShutdownSubmitTool();

	// Only the headless modes carry a verdict; the GUI path returns 0.
	return ExitCode;
}

UE::Tasks::TTask<TUniquePtr<FModelInterface>> SyncConfigAndInitializeModelInterface()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolApp::PreloadModules);

	FModuleManager::LoadModuleChecked<FHttpModule>("HTTP");

	return UE::Tasks::Launch(UE_SOURCE_LOCATION, [] {
		const double ConfigPhaseStart = FPlatformTime::Seconds();

		// The provider is chosen at runtime by the provider selector (-provider, Perforce arguments, the
		// -root-dir Lore marker); the config layers and the command line rules ask the same selector.
		FString RootDir;
		FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::RootDir, RootDir);
		TSharedPtr<ISTSourceControlService> SourceControlService;
		const FSubmitToolProviderSelection ProviderSelection = FCmdLineParameters::Get().GetProviderSelection();
		UE_LOGF(LogSubmitToolDebug, Log, "Source control provider: %ls (reason: %ls).",
			FSubmitToolProviderSelector::GetProviderName(ProviderSelection.Provider), FSubmitToolProviderSelector::GetReasonName(ProviderSelection.Reason));
		if (!ProviderSelection.SessionError.IsEmpty())
		{
			UE_LOGF(LogSubmitTool, Error, "%ls", *ProviderSelection.SessionError);
			FModelInterface::SetErrorState();
		}
		const bool bIsLoreWorkspace = ProviderSelection.IsLore();
		if (bIsLoreWorkspace)
		{
			// Only the Lore provider loads the Lore library; a failure is a session error that names it.
			FString LoreError;
			if (ProviderSelection.SessionError.IsEmpty() && !FLoreRuntime::Initialize(LoreError))
			{
				UE_LOGF(LogSubmitTool, Error, "Lore cannot run: %ls", *LoreError);
				FModelInterface::SetErrorState();
			}
			SourceControlService = MakeShared<FSubmitToolLore>(RootDir);
		}
		else
		{
			SourceControlService = MakeShared<FSubmitToolPerforce>();
		}
		FSubmitToolParametersBuilder ParametersBuilder;
		FGeneralParameters GeneralParameters = ParametersBuilder.ReadGeneralParametersFromLocalConfig();
		FConfigServiceClient ConfigService(ParametersBuilder.ReadConfigServiceParametersFromLocalConfig(), MakeConfigServiceEnvironment(ProviderSelection.Provider, RootDir));
		// Before any source control call, so the request runs alongside the print and the sync.
		ConfigService.Start();
		if (ConfigService.GetStreamRollout() != EConfigServiceRollout::Off)
		{
			// Started here rather than with the model, so the stream is known while the service can still be asked again.
			ConfigService.SetVerifiedStream(SourceControlService->GetStartupStreamKey());
		}

		TSharedPtr<TMap<FString, FSharedBuffer>> PrintedFiles = MakeShared<TMap<FString, FSharedBuffer>>();
		UE::Tasks::TTask<bool> PrintTask;
		// The startup config overlay is a //depot file; Lore gets it from the config service once that is wired in.
		// Syncing a Lore workspace stays the user's.
		if (bIsLoreWorkspace)
		{
			UE_LOGF(LogSubmitToolDebug, Log, "Lore: skipping %d startup print path(s) and %d startup sync path(s).", GeneralParameters.PrintOnStartupPaths.Num(), GeneralParameters.SyncOnStartupPaths.Num());
		}
		else if (GeneralParameters.PrintOnStartupPaths.Num() > 0)
		{
			TArray<FString> DepotPaths;
			GeneralParameters.PrintOnStartupPaths.GetKeys(DepotPaths);

			PrintTask = SourceControlService->DownloadFiles(MoveTemp(DepotPaths), PrintedFiles, true);
		}

		if(!bIsLoreWorkspace && GeneralParameters.SyncOnStartupPaths.Num() > 0)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolApp::SyncOnStartupFiles);
			TArray<FString> Files;
			Files.Reserve(GeneralParameters.SyncOnStartupPaths.Num());
			for (const FString& Path : GeneralParameters.SyncOnStartupPaths)
			{
				Files.Add(FConfiguration::SubstituteAndNormalizeFilename(Path));
			}

			FSCCommandConfig AdditionalConfig;
			AdditionalConfig.bSilentErrors = true;
			SourceControlService->RunSyncCommand(TEXT("sync"), MoveTemp(Files), AdditionalConfig);
		}

		if (PrintTask.IsValid())
		{
			PrintTask.Wait(FTimespan::FromSeconds(5));
		}

		// One deadline from the start of this task, so the service only adds time when it outlasts the print and the sync.
		ConfigService.WaitForResult(ConfigService.GetStartupWait(ConfigPhaseStart, FPlatformTime::Seconds()));
		const bool bPrinted = PrintTask.IsValid() && PrintTask.IsCompleted();
		FConfigFile PrintedOverlay;
		if (bPrinted && ConfigService.IsEnabled())
		{
			TMap<FString, FString> PrintTargets;
			for (const TPair<FString, FString>& PrintPath : GeneralParameters.PrintOnStartupPaths)
			{
				PrintTargets.Add(PrintPath.Key, FConfiguration::Substitute(PrintPath.Value));
			}
			PrintedOverlay = ConfigService.ParsePrintedOverlay(*PrintedFiles, PrintTargets, ParametersBuilder.GetPrintOverlayFiles());
			// The printed overlay can lower this run's rollout, so a bad service generation is rolled back by a //depot edit.
			ConfigService.ApplyPrintKillSwitch(PrintedOverlay);
		}

		if (bPrinted && ConfigService.ShouldWritePrint())
		{
			for (const TPair<FString, FSharedBuffer>& PrintedFile : *PrintedFiles)
			{
				if (GeneralParameters.PrintOnStartupPaths.Contains(PrintedFile.Key))
				{
					FString LocalPath = FConfiguration::Substitute(GeneralParameters.PrintOnStartupPaths[PrintedFile.Key]);
					if (TUniquePtr<FArchive> File{ IFileManager::Get().CreateFileWriter(*LocalPath, FILEWRITE_EvenIfReadOnly) })
					{
						File->Serialize(const_cast<void*>(PrintedFile.Value.GetData()), PrintedFile.Value.GetSize());
					}
				}
			}
		}
		ParametersBuilder.AddConfigServiceLayers(ConfigService);

		FSubmitToolParameters Parameters = ParametersBuilder.LoadConfigFromFiles();
		ConfigService.CompareShadow(bPrinted ? &PrintedOverlay : nullptr, ParametersBuilder.FindLoadedConfig());
		ConfigService.SetPhaseMs(FMath::RoundToInt32((FPlatformTime::Seconds() - ConfigPhaseStart) * 1000.0));
		ConfigService.LogOutcome();
		Parameters.ConfigServiceOutcome = ConfigService.GetOutcome();

		TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolApp::InitializeModelInterface);
		// Create a new instance of model Interface so that UI can communicate
		return MakeUnique<FModelInterface>(MoveTemp(Parameters), SourceControlService);
	});
}

FString GetUserPrefsPath()
{
	return FPaths::Combine(FSubmitToolCoreUtils::GetLocalAppDataPath(), "SubmitTool", "SubmitToolPrefs.ini");
}
//Test comment for submit tool testing (remove if needed) x6
#undef LOCTEXT_NAMESPACE
