// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ToolsetRegistryEditor/MarkdownSkillProvider.h"

#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Paths.h"
#include "Templates/UniquePtr.h"
#include "ToolsetRegistry/AgentSkill.h"
#include "ToolsetRegistryEditor/MarkdownSkillScanController.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "Misc/ScopeExit.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogAgentMarkdownSkills, Log, All);

// The project's skills share one source name in every project, as its content shares the /Game/ mount point, so their IDs survive a move between projects.
static const TCHAR* const ProjectSkillSourceName = TEXT("Game");

static TAutoConsoleVariable<bool> CVarAgentMarkdownSkillsEnabled(
	TEXT("AgentMarkdownSkills.Enabled"),
	true,
	TEXT("Publishes the skills/<name>/SKILL.md bundles of mounted plugins and of the project as agent skills. A change takes effect immediately."));

/** Publishes the Markdown skills of mounted plugins and of the project while AgentMarkdownSkills.Enabled is on; all operations run on the game thread. */
class FMarkdownSkillProvider
{
public:
	void Startup()
	{
		check(IsInGameThread());
		ExitHandle = FCoreDelegates::OnPreExit.AddRaw(this, &FMarkdownSkillProvider::Shutdown);
		CVarAgentMarkdownSkillsEnabled.AsVariable()->SetOnChangedCallback(FConsoleVariableDelegate::CreateRaw(this, &FMarkdownSkillProvider::OnEnabledChanged));
		if (CVarAgentMarkdownSkillsEnabled.GetValueOnGameThread())
		{
			Start();
		}
	}

	void Shutdown()
	{
		check(IsInGameThread());
		CVarAgentMarkdownSkillsEnabled.AsVariable()->SetOnChangedCallback(FConsoleVariableDelegate());
		FCoreDelegates::OnPreExit.Remove(ExitHandle);
		Stop();
	}

private:
	void OnEnabledChanged(IConsoleVariable* Variable)
	{
		if (Variable->GetBool())
		{
			Start();
		}
		else
		{
			Stop();
		}
	}

	void Start()
	{
		check(IsInGameThread());
		if (!bStopped)
		{
			return;
		}

		bStopped = false;
		Controller = MakeUnique<UE::AgentMarkdownSkills::Private::FScanController>();
		MountStateHandle = IPluginManager::Get().OnPluginMountStateChanged().AddRaw(this, &FMarkdownSkillProvider::OnPluginMountStateChanged);
		RefreshCommand = IConsoleManager::Get().RegisterConsoleCommand(TEXT("AgentMarkdownSkills.Refresh"), TEXT("Rescan the Markdown skills of enabled plugins and the project."),
			FConsoleCommandDelegate::CreateRaw(this, &FMarkdownSkillProvider::Refresh), ECVF_Default);
		TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FMarkdownSkillProvider::Tick));
		UE::ToolsetRegistry::SetAgentSkillSnapshotPublisher([this]() { PublishNow(); });
		Refresh();
	}

	void OnPluginMountStateChanged(IPlugin& Plugin)
	{
		// A plugin that mounts under the project's source name takes over its IDs, so the project's skills go the same way.
		if (!Plugin.IsMounted() || Plugin.GetName() == ProjectSkillSourceName)
		{
			// An unmounted plugin's skills stop being readable now, not when the rescan lands.
			UE::ToolsetRegistry::RemoveAgentSkillSnapshotRecords(FString::Printf(TEXT("skill://%s/"), *Plugin.GetName()));
		}

		Refresh();
	}

	/** Coalesces a rescan of the mounted plugins and the project. The published skills stay readable until its result replaces them. */
	void Refresh()
	{
		check(IsInGameThread());
		if (bStopped)
		{
			return;
		}

		TArray<UE::AgentCapability::FPluginSkillSource> Sources;
		for (const TSharedRef<IPlugin>& Plugin : GetSourcePlugins())
		{
			Sources.Add({ Plugin->GetName(), Plugin->GetBaseDir() });
		}

		if (TOptional<UE::AgentCapability::FPluginSkillSource> ProjectSource = GetProjectSource())
		{
			Sources.Add(MoveTemp(*ProjectSource));
		}
#if WITH_DEV_AUTOMATION_TESTS
		++ScanRequests;
#endif
		Controller->Request(MoveTemp(Sources));
	}

	/**
	 * The project's own Skills directory, published as skill://Game/<bundle>.
	 * Unset without a project, and while an enabled plugin is named Game: that plugin keeps the IDs.
	 */
	TOptional<UE::AgentCapability::FPluginSkillSource> GetProjectSource()
	{
		UE::AgentCapability::FPluginSkillSource Source;
		if (FApp::HasProjectName() && FPaths::IsProjectFilePathSet())
		{
			Source = { ProjectSkillSourceName, FPaths::ProjectDir() };
		}
#if WITH_DEV_AUTOMATION_TESTS
		if (TestProjectSource.IsSet())
		{
			Source = *TestProjectSource;
		}
#endif
		if (Source.Name.IsEmpty())
		{
			return {};
		}

		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindEnabledPlugin(Source.Name);
		if (Plugin.IsValid() && Plugin->IsMounted())
		{
			// A rescan follows every plugin mount change, so the warning is logged once, not on every scan.
			if (!bProjectNameCollisionLogged)
			{
				bProjectNameCollisionLogged = true;
				UE_LOGF(LogAgentMarkdownSkills, Warning, "Skipping the project's Markdown skills: an enabled plugin is named '%ls', the name they are published under.", *Source.Name);
			}

			return {};
		}

		return Source;
	}

	TArray<TSharedRef<IPlugin>> GetSourcePlugins() const
	{
		TArray<TSharedRef<IPlugin>> Plugins = IPluginManager::Get().GetEnabledPlugins();
		// A plugin can be enabled without being mounted, and only a mount-state change triggers a rescan.
		Plugins.RemoveAll([](const TSharedRef<IPlugin>& Plugin) { return !Plugin->IsMounted(); });
#if WITH_DEV_AUTOMATION_TESTS
		Plugins.RemoveAll([this](const TSharedRef<IPlugin>& Plugin) { return TestExcludedPlugins.Contains(Plugin->GetName()); });
#endif
		return Plugins;
	}

	bool Tick(float)
	{
		TryPublish();
		return true;
	}

	/** Leads the skill body with its file path, which is what lets an agent read the files the body links beside it. */
	static FString MakeInstructions(const UE::AgentCapability::FCapability& Skill)
	{
		return FString::Printf(TEXT("Source file: %s\nResolve relative Markdown links against this file's directory and read linked files from disk as needed.\n\n"), *FPaths::ConvertRelativePathToFull(Skill.SourceFile)) + Skill.Instructions;
	}

	/** Publishes a finished scan. An incomplete scan publishes what it read; its warnings say what was skipped. */
	bool TryPublish()
	{
		UE::AgentCapability::FPluginSkillScanResult Result;
		if (!Controller->Poll(Result))
		{
			return false;
		}

		TArray<UE::ToolsetRegistry::FAgentSkillSnapshot> Records;
		for (UE::AgentCapability::FCapability& Skill : Result.Capabilities)
		{
			Records.Add({ MoveTemp(Skill.Id), MoveTemp(Skill.Description), MakeInstructions(Skill) });
		}

		// A rescan follows every plugin mount change, so a warning is logged when it first appears, not on every scan.
		TSet<FString> Warnings;
		for (FString& Warning : Result.Warnings)
		{
			if (!LoggedWarnings.Contains(Warning))
			{
				UE_LOGF(LogAgentMarkdownSkills, Warning, "%ls", *Warning);
			}

			Warnings.Add(MoveTemp(Warning));
		}

		LoggedWarnings = MoveTemp(Warnings);

		UE::ToolsetRegistry::ReplaceAgentSkillSnapshot(MoveTemp(Records));
		return true;
	}

	/** Waits for the scans in flight and publishes the newest result, so a read that arrives first gets a complete answer. */
	void PublishNow()
	{
		check(IsInGameThread());
		while (Controller && Controller->IsBusy())
		{
			Controller->CompleteCurrentTask();
			TryPublish();
		}
	}

	void Stop()
	{
		check(IsInGameThread());
		if (bStopped)
		{
			return;
		}

		bStopped = true;
		UE::ToolsetRegistry::SetAgentSkillSnapshotPublisher({});
		UE::ToolsetRegistry::RemoveAgentSkillSnapshot();
		IPluginManager::Get().OnPluginMountStateChanged().Remove(MountStateHandle);
		FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
		if (RefreshCommand)
		{
			IConsoleManager::Get().UnregisterConsoleObject(RefreshCommand);
			RefreshCommand = nullptr;
		}

		Controller->Shutdown();
		Controller.Reset();
		LoggedWarnings.Reset();
	}

	TUniquePtr<UE::AgentMarkdownSkills::Private::FScanController> Controller;
	FDelegateHandle MountStateHandle;
	FDelegateHandle ExitHandle;
	FTSTicker::FDelegateHandle TickerHandle;
	IConsoleObject* RefreshCommand = nullptr;
	/** Warnings of the last published scan. */
	TSet<FString> LoggedWarnings;
	bool bStopped = true;
	bool bProjectNameCollisionLogged = false;
#if WITH_DEV_AUTOMATION_TESTS
	friend class FMarkdownCodeOnlyUnmountTest;
	friend class FMarkdownStopAndRestartTest;
	friend class FMarkdownProjectRootTest;
	TSet<FString> TestExcludedPlugins;
	/** Stands in for the project. An empty name leaves the scan without a project source. */
	TOptional<UE::AgentCapability::FPluginSkillSource> TestProjectSource;
	int32 ScanRequests = 0;
#endif
};

static TUniquePtr<FMarkdownSkillProvider> GMarkdownSkillProvider;
static FDelegateHandle GMarkdownSkillProviderEngineInitHandle;

void UE::ToolsetRegistry::Private::StartMarkdownSkillProvider()
{
	check(IsInGameThread());
	GMarkdownSkillProvider = MakeUnique<FMarkdownSkillProvider>();
	if (GEngine && GEngine->IsInitialized())
	{
		GMarkdownSkillProvider->Startup();
		return;
	}

	// The first scan waits for engine initialization, when the plugins enabled at startup are mounted.
	GMarkdownSkillProviderEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddLambda([]()
	{
		GMarkdownSkillProvider->Startup();
	});
}

void UE::ToolsetRegistry::Private::StopMarkdownSkillProvider()
{
	check(IsInGameThread());
	FCoreDelegates::GetOnPostEngineInit().Remove(GMarkdownSkillProviderEngineInitHandle);
	GMarkdownSkillProviderEngineInitHandle.Reset();
	if (GMarkdownSkillProvider)
	{
		GMarkdownSkillProvider->Shutdown();
		GMarkdownSkillProvider.Reset();
	}
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMarkdownCodeOnlyUnmountTest, "AIAssistant.AgentMarkdownSkills.CodeOnlyUnmount",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMarkdownCodeOnlyUnmountTest::RunTest(const FString& Parameters)
{
	if (!GMarkdownSkillProvider)
	{
		AddError(TEXT("The Markdown skill provider is not running."));
		return false;
	}

	FMarkdownSkillProvider& Provider = *GMarkdownSkillProvider;
	if (Provider.bStopped)
	{
		AddInfo(TEXT("Skipped: AgentMarkdownSkills.Enabled is off."));
		return true;
	}

	// A host may deny Markdown IDs through the path permission list, which would hide the fixture skill.
	FPathPermissionList SavedPermissions = UAgentSkillToolset::GetSkillPathPermissionList();
	UAgentSkillToolset::SetSkillPathPermissionList() = FPathPermissionList();
	// Keep scan-error assertions independent of other enabled plugins' skill content.
	const TSet<FString> SavedTestExcludedPlugins = Provider.TestExcludedPlugins;
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPlugins())
	{
		Provider.TestExcludedPlugins.Add(Plugin->GetName());
	}
	const TOptional<UE::AgentCapability::FPluginSkillSource> SavedTestProjectSource = Provider.TestProjectSource;
	Provider.TestProjectSource = UE::AgentCapability::FPluginSkillSource();
	ON_SCOPE_EXIT
	{
		Provider.TestProjectSource = SavedTestProjectSource;
		Provider.TestExcludedPlugins = SavedTestExcludedPlugins;
		UAgentSkillToolset::SetSkillPathPermissionList() = MoveTemp(SavedPermissions);
		Provider.Refresh();
		// Later readers get the restored plugins' skills, not the set published while they were excluded.
		Provider.PublishNow();
	};
	// Start from a published set, so a read below cannot trigger the wait for a first publication.
	Provider.Refresh();
	Provider.PublishNow();
	for (bool bContent : { false, true })
	{
		const FString Name = TEXT("MarkdownUnmount") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString Root = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), Name));
		const FString DescriptorPath = FPaths::Combine(Root, Name + TEXT(".uplugin"));
		const FString Bundle = FPaths::Combine(Root, TEXT("skills/test"));
		const FString Id = FString::Printf(TEXT("skill://%s/test"), *Name);
		IPluginManager& Plugins = IPluginManager::Get();
		int32 MountNotifications = 0;
		int32 UnmountNotifications = 0;
		const FDelegateHandle StateHandle = Plugins.OnPluginMountStateChanged().AddLambda([this, &Name, &MountNotifications, &UnmountNotifications](IPlugin& Plugin)
		{
			if (Plugin.GetName() == Name)
			{
				if (Plugin.IsMounted())
				{
					++MountNotifications;
				}
				else
				{
					++UnmountNotifications;
				}
				TestEqual(TEXT("Explicit mount state agrees with enabled state during notification"), Plugin.IsEnabled(), Plugin.IsMounted());
			}
		});
		auto CheckLegacyEvent = [this, &Name, bContent](IPlugin& Plugin)
		{
			if (Plugin.GetName() == Name)
			{
				TestTrue(TEXT("Code-only mounts and unmounts do not notify legacy listeners"), bContent);
			}
		};
		const FDelegateHandle LegacyMount = Plugins.OnNewPluginMounted().AddLambda(CheckLegacyEvent);
		const FDelegateHandle LegacyUnmount = Plugins.OnPluginUnmounted().AddLambda(CheckLegacyEvent);
		ON_SCOPE_EXIT
		{
			Plugins.OnNewPluginMounted().Remove(LegacyMount);
			Plugins.OnPluginUnmounted().Remove(LegacyUnmount);
			Plugins.OnPluginMountStateChanged().Remove(StateHandle);
			Plugins.UnmountExplicitlyLoadedPlugin(Name, nullptr);
			Plugins.RemoveFromPluginsList(DescriptorPath);
			Provider.PublishNow();
			IFileManager::Get().DeleteDirectory(*Root, false, true);
		};
		FPluginDescriptor Descriptor;
		Descriptor.bExplicitlyLoaded = true;
		Descriptor.bCanContainContent = bContent;
		FText Failure;
		if (!TestTrue(TEXT("Fixture directory"), IFileManager::Get().MakeDirectory(*Bundle, true))
			|| !TestTrue(TEXT("Fixture descriptor"), Descriptor.Save(DescriptorPath, Failure))
			|| !TestTrue(TEXT("Fixture skill"), FFileHelper::SaveStringToFile(TEXT("---\nname: test\ndescription: Unmount fixture\n---\nUnmount body"), *FPaths::Combine(Bundle, TEXT("SKILL.md"))))
			|| !TestTrue(TEXT("Plugin registered"), Plugins.AddToPluginsList(DescriptorPath, &Failure))
			|| !TestTrue(TEXT("Plugin mounted"), Plugins.MountExplicitlyLoadedPlugin(Name)))
		{
			return false;
		}
		// A host may deny a plugin's Markdown IDs as it mounts.
		UAgentSkillToolset::SetSkillPathPermissionList() = FPathPermissionList();
		TestFalse(TEXT("A mounted plugin's skill is not readable before its scan is published"), UAgentSkillToolset::GetSkills({ Id }).Contains(Id));
		Provider.Controller->CompleteCurrentTask();
		TestFalse(TEXT("Worker completion alone does not publish"), UAgentSkillToolset::GetSkills({ Id }).Contains(Id));
		Provider.Tick(0);
		Provider.PublishNow();
		auto IsFixtureInstructions = [](const FString& Instructions)
		{
			return Instructions.StartsWith(TEXT("Source file: ")) && Instructions.Contains(TEXT("/skills/test/SKILL.md\n")) && Instructions.EndsWith(TEXT("\n\nUnmount body"));
		};
		TestTrue(TEXT("Mounted plugin publishes skill with its file path"), IsFixtureInstructions(UAgentSkillToolset::GetSkills({ Id }).FindRef(Id).Instructions));
		TestEqual(TEXT("Published skill is listed with its description"), UAgentSkillToolset::ListSkills().FindRef(Id), FString(TEXT("Unmount fixture")));
		UE::ToolsetRegistry::RemoveAgentSkillSnapshot();
		Provider.Refresh();
		TestTrue(TEXT("A read before any publication waits for the scan"), UAgentSkillToolset::GetSkills({ Id }).Contains(Id));
		if (!bContent)
		{
			const int32 RequestsBeforeRepeat = Provider.ScanRequests;
			TestTrue(TEXT("Repeated code-only mount succeeds"), Plugins.MountExplicitlyLoadedPlugin(Name));
			TestEqual(TEXT("Repeated mount does not restart discovery"), Provider.ScanRequests, RequestsBeforeRepeat);
		}
		TestEqual(TEXT("One mount notification"), MountNotifications, 1);
		const FString InvalidBundle = FPaths::Combine(Root, TEXT("skills/invalid"));
		TestTrue(TEXT("Invalid bundle directory"), IFileManager::Get().MakeDirectory(*InvalidBundle, true));
		TestTrue(TEXT("Invalid bundle file"), FFileHelper::SaveStringToFile(TEXT("invalid metadata"), *FPaths::Combine(InvalidBundle, TEXT("SKILL.md"))));
		AddExpectedError(TEXT("invalid metadata or name/directory mismatch"), EAutomationExpectedErrorFlags::Contains, 1);
		Provider.Refresh();
		TestTrue(TEXT("Published skill stays readable during a rescan"), UAgentSkillToolset::GetSkills({ Id }).Contains(Id));
		Provider.PublishNow();
		// The expected error above allows one occurrence, so a rescan that repeated the warning would fail here.
		Provider.Refresh();
		Provider.PublishNow();
		TestTrue(TEXT("Skipping an invalid bundle keeps the valid one listed"), UAgentSkillToolset::ListSkills().Contains(Id));
		TestFalse(TEXT("Invalid bundle is not listed"), UAgentSkillToolset::ListSkills().Contains(FString::Printf(TEXT("skill://%s/invalid"), *Name)));
		TestTrue(TEXT("Remove invalid bundle"), IFileManager::Get().DeleteDirectory(*InvalidBundle, false, true));
		Provider.Refresh();
		Provider.PublishNow();
		TestTrue(TEXT("Valid bundle is still readable after the next scan"), UAgentSkillToolset::GetSkills({ Id }).Contains(Id));
		TestTrue(TEXT("Plugin unmount succeeds"), Plugins.UnmountExplicitlyLoadedPlugin(Name, &Failure));
		TestEqual(TEXT("One unmount notification"), UnmountNotifications, 1);
		TestFalse(TEXT("Plugin disabled after unmount returns"), Plugins.FindPlugin(Name)->IsEnabled());
		TestFalse(TEXT("Plugin unmounted after unmount returns"), Plugins.FindPlugin(Name)->IsMounted());
		TestTrue(TEXT("Unmount immediately revokes the published skill"), UAgentSkillToolset::GetSkills({ Id }).IsEmpty());
		Provider.PublishNow();
		TestFalse(TEXT("Unmounted plugin cannot be republished"), UAgentSkillToolset::ListSkills().Contains(Id));
		TestTrue(TEXT("Plugin remount succeeds"), Plugins.MountExplicitlyLoadedPlugin(Name));
		TestEqual(TEXT("Exactly one new mount notification on remount"), MountNotifications, 2);
		UAgentSkillToolset::SetSkillPathPermissionList() = FPathPermissionList();
		Provider.PublishNow();
		TestTrue(TEXT("Remounted plugin republishes skill"), IsFixtureInstructions(UAgentSkillToolset::GetSkills({ Id }).FindRef(Id).Instructions));
		TestTrue(TEXT("Remounted plugin unmount succeeds"), Plugins.UnmountExplicitlyLoadedPlugin(Name, &Failure));
		TestEqual(TEXT("Exactly one new unmount notification"), UnmountNotifications, 2);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMarkdownStopAndRestartTest, "AIAssistant.AgentMarkdownSkills.StopAndRestart",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMarkdownStopAndRestartTest::RunTest(const FString& Parameters)
{
	if (!GMarkdownSkillProvider)
	{
		AddError(TEXT("The Markdown skill provider is not running."));
		return false;
	}

	FMarkdownSkillProvider& Provider = *GMarkdownSkillProvider;
	// Drives what a change of AgentMarkdownSkills.Enabled calls; writing the variable here would leave an override behind.
	const bool bWasStopped = Provider.bStopped;
	ON_SCOPE_EXIT
	{
		if (bWasStopped)
		{
			Provider.Stop();
		}
		else
		{
			Provider.Start();
			Provider.PublishNow();
		}
	};

	Provider.Stop();
	TestTrue(TEXT("Stopping ends scanning"), Provider.bStopped && !Provider.Controller.IsValid());
	for (const TPair<FString, FString>& Skill : UAgentSkillToolset::ListSkills())
	{
		TestFalse(TEXT("No Markdown skill is listed while stopped"), Skill.Key.StartsWith(TEXT("skill://")));
	}

	Provider.Start();
	TestTrue(TEXT("Starting resumes scanning"), !Provider.bStopped && Provider.Controller.IsValid());
	const int32 RequestsBeforeRepeat = Provider.ScanRequests;
	Provider.Start();
	TestEqual(TEXT("Starting while running does not restart scanning"), Provider.ScanRequests, RequestsBeforeRepeat);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMarkdownProjectRootTest, "AIAssistant.AgentMarkdownSkills.ProjectRoot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMarkdownProjectRootTest::RunTest(const FString& Parameters)
{
	if (!GMarkdownSkillProvider)
	{
		AddError(TEXT("The Markdown skill provider is not running."));
		return false;
	}

	FMarkdownSkillProvider& Provider = *GMarkdownSkillProvider;
	if (Provider.bStopped)
	{
		AddInfo(TEXT("Skipped: AgentMarkdownSkills.Enabled is off."));
		return true;
	}

	const TSharedPtr<IPlugin> NamesakePlugin = IPluginManager::Get().FindEnabledPlugin(ProjectSkillSourceName);
	if (NamesakePlugin.IsValid() && NamesakePlugin->IsMounted())
	{
		AddInfo(TEXT("Skipped: an enabled plugin has the name the project's skills are published under."));
		return true;
	}

	const FString Name = TEXT("MarkdownProject") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Root = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), Name));
	const FString Bundle = FPaths::Combine(Root, TEXT("Skills/test"));
	const FString Id = FString::Printf(TEXT("skill://%s/test"), ProjectSkillSourceName);

	// A host may deny Markdown IDs through the path permission list, which would hide the fixture skill.
	FPathPermissionList SavedPermissions = UAgentSkillToolset::GetSkillPathPermissionList();
	UAgentSkillToolset::SetSkillPathPermissionList() = FPathPermissionList();
	// Keep the assertions independent of the enabled plugins' skill content.
	const TSet<FString> SavedTestExcludedPlugins = Provider.TestExcludedPlugins;
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPlugins())
	{
		Provider.TestExcludedPlugins.Add(Plugin->GetName());
	}
	const TOptional<UE::AgentCapability::FPluginSkillSource> SavedTestProjectSource = Provider.TestProjectSource;
	const bool bSavedProjectNameCollisionLogged = Provider.bProjectNameCollisionLogged;
	ON_SCOPE_EXIT
	{
		Provider.bProjectNameCollisionLogged = bSavedProjectNameCollisionLogged;
		Provider.TestProjectSource = SavedTestProjectSource;
		Provider.TestExcludedPlugins = SavedTestExcludedPlugins;
		UAgentSkillToolset::SetSkillPathPermissionList() = MoveTemp(SavedPermissions);
		Provider.Refresh();
		// Later readers get the real sources' skills, not the set published from the fixture.
		Provider.PublishNow();
		IFileManager::Get().DeleteDirectory(*Root, false, true);
	};

	if (!TestTrue(TEXT("Fixture project directory"), IFileManager::Get().MakeDirectory(*Root, true)))
	{
		return false;
	}

	auto IsAnyMarkdownSkillListed = []()
	{
		for (const TPair<FString, FString>& Skill : UAgentSkillToolset::ListSkills())
		{
			if (Skill.Key.StartsWith(TEXT("skill://")))
			{
				return true;
			}
		}

		return false;
	};

	Provider.TestProjectSource = UE::AgentCapability::FPluginSkillSource{ ProjectSkillSourceName, Root };
	Provider.Refresh();
	Provider.PublishNow();
	// Any warning would fail the test, so this also shows that a missing Skills directory is not reported.
	TestFalse(TEXT("A project without a Skills directory publishes no skill"), IsAnyMarkdownSkillListed());

	if (!TestTrue(TEXT("Fixture bundle directory"), IFileManager::Get().MakeDirectory(*Bundle, true))
		|| !TestTrue(TEXT("Fixture skill"), FFileHelper::SaveStringToFile(TEXT("---\nname: test\ndescription: Project fixture\n---\nProject body"), *FPaths::Combine(Bundle, TEXT("SKILL.md")))))
	{
		return false;
	}

	Provider.Refresh();
	Provider.PublishNow();
	TestEqual(TEXT("A project skill is listed under the shared project name"), UAgentSkillToolset::ListSkills().FindRef(Id), FString(TEXT("Project fixture")));
	const FString Instructions = UAgentSkillToolset::GetSkills({ Id }).FindRef(Id).Instructions;
	TestTrue(TEXT("A project skill is read with its file path"), Instructions.StartsWith(TEXT("Source file: ")) && Instructions.Contains(TEXT("/Skills/test/SKILL.md\n")) && Instructions.EndsWith(TEXT("\n\nProject body")));

	// This module's own plugin is enabled and mounted whenever the test runs.
	const FString PluginName = TEXT("ToolsetRegistry");
	Provider.TestProjectSource = UE::AgentCapability::FPluginSkillSource{ PluginName, Root };
	Provider.bProjectNameCollisionLogged = false;
	AddExpectedError(TEXT("an enabled plugin is named 'ToolsetRegistry'"), EAutomationExpectedErrorFlags::Contains, 1);
	Provider.Refresh();
	Provider.PublishNow();
	// The expected error above allows one occurrence, so a rescan that repeated the warning would fail here.
	Provider.Refresh();
	Provider.PublishNow();
	TestFalse(TEXT("Project skills published under an enabled plugin's name are skipped"), IsAnyMarkdownSkillListed());
	return true;
}
#endif
