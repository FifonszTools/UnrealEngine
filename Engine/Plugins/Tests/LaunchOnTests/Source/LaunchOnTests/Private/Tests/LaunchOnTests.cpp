// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "CookerSettings.h"
#include "Editor.h"
#include "Engine/World.h"
#include "FileHelpers.h"
#include "GameMapsSettings.h"
#include "HAL/PlatformTime.h"
#include "ILauncherTask.h"
#include "ILauncherWorker.h"
#include "Interfaces/ITargetDevice.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Internationalization/Regex.h"
#include "ITargetDeviceProxy.h"
#include "ITargetDeviceProxyManager.h"
#include "ITargetDeviceServicesModule.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/OutputDevice.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Modules/ModuleManager.h"
#include "PlatformInfo.h"
#include "Settings/LevelEditorPlaySettings.h"
#include "Tests/AutomationEditorCommon.h"
#include "UObject/Package.h"

#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogLaunchOnAutomation, Log, All);

/**
 * Editor.LaunchOn: the editor's Launch On to one device reserved for the run, driven by the UE.LaunchOn Gauntlet test.
 *
 * The Gauntlet test reserves the device, writes its id to a hand-off file (-LaunchOnReservedDeviceFile=), and after this test
 * logs DeployedLine it launches the deployed app itself, judges it, and writes the verdict to a done file
 * (-LaunchOnClientDoneFile=, -LaunchOnClientDoneSeconds=). The editor must stay up until then: it owns the Zen server the app
 * reads its data from. Without the hand-off switch both tests are skipped, so they are safe in any group run.
 */
namespace UE::LaunchOnTests
{
	/** Keep the switch names in sync with UE.LaunchOn.cs (GetConfiguration) and LaunchOnDoneFile.cs (LaunchOnDeviceHandOff.EditorSwitch). */
	static constexpr const TCHAR* ReservedDeviceFileSwitch = TEXT("LaunchOnReservedDeviceFile=");
	static constexpr const TCHAR* ClientDoneFileSwitch = TEXT("LaunchOnClientDoneFile=");
	static constexpr const TCHAR* ClientDoneSecondsSwitch = TEXT("LaunchOnClientDoneSeconds=");

	/** The Gauntlet test waits for this text in the editor log before it launches the app; keep in sync with DeployedLine in UE.LaunchOn.cs. */
	static constexpr const char* DeployedLine = "LaunchOn: deployed to the reserved device";

	/** The hand-off file is written right after the Gauntlet session starts, while the editor may still be booting. */
	static constexpr double HandOffTimeoutSeconds = 10.0 * 60.0;

	/** Device detection polls adb every 10 seconds and proxies are pinged every 2.5 seconds, so this leaves a wide margin. */
	static constexpr double DeviceTimeoutSeconds = 180.0;

	static constexpr double PollIntervalSeconds = 1.0;

	/**
	 * A cold cook (empty shader and DDC caches on the agent) took over an hour on the farm, past FWaitToFinishCookByTheBookCommand's 1 hour.
	 * Keep in sync with LaunchOnConfig.EditorLauncherWaitSeconds in UE.LaunchOn.cs, which sizes the Gauntlet test's deadlines from it.
	 */
	static constexpr double LauncherTimeoutSeconds = 2.0 * 60.0 * 60.0;

	/** UAT reports cook progress every few seconds; this long without a line means it hangs, so fail well before the launcher deadline. */
	static constexpr double UatSilenceTimeoutSeconds = 20.0 * 60.0;

	/**
	 * A canceled launcher kills UAT's process tree and force-stops the app UAT started (LauncherWorker.cpp, Run), which takes seconds;
	 * this long still busy means the launcher hangs.
	 */
	static constexpr double LauncherStopTimeoutSeconds = 60.0;

	/**
	 * UAT's lines go to LogPlayLevel, which the Gauntlet editor idle check doesn't count, and nothing else logs while the app runs, so
	 * this test logs on an Automation channel at this interval to keep that check fed.
	 */
	static constexpr double HeartbeatIntervalSeconds = 60.0;

	/** UAT output lines kept for the failure report: enough to show the failing UAT stage and its error. */
	static constexpr int32 MaxKeptOutputLines = 80;

	/** The value of a -Switch=Value on the editor command line; quoted values may hold spaces. */
	static bool TryGetSwitch(const TCHAR* Switch, FString& OutValue)
	{
		return FParse::Value(FCommandLine::Get(), Switch, OutValue) && !OutValue.IsEmpty();
	}

	/** Vanilla game target platforms, e.g. Android but not its texture-format flavors: Launch On device ids use their names. */
	static TArray<ITargetPlatform*> GetGameTargetPlatforms()
	{
		TArray<ITargetPlatform*> Result;
		for (ITargetPlatform* TargetPlatform : GetTargetPlatformManagerRef().GetTargetPlatforms())
		{
			const PlatformInfo::FTargetPlatformInfo& Info = TargetPlatform->GetTargetPlatformInfo();
			if (Info.IsVanilla() && Info.PlatformType == EBuildTargetType::Game)
			{
				Result.Add(TargetPlatform);
			}
		}
		return Result;
	}

	/**
	 * The reserved device. Its ids can carry a serial or an address, so this test doesn't log them and the UAT lines it keeps for the
	 * report are redacted (FUatOutput). The editor's own log may still show them: PlayLevelViaLauncher.cpp logs the launcher device id
	 * and forwards UAT's lines unchanged.
	 */
	struct FReservedDevice
	{
		/** The id from the hand-off file, as the target platform names the device */
		FString RawId;
		/** The Launch On device id (Platform@Name) */
		FString LaunchOnDeviceId;
		FString PlatformName;
	};

	/**
	 * Keeps UAT's output lines, which the editor forwards to its log as "UAT: ..." in LogPlayLevel (PlayLevelViaLauncher.cpp
	 * HandleOutputReceived), and the time of the last one. Only this copy, which goes to the test report, has the device id and
	 * addresses removed; the editor log keeps the lines as UAT wrote them. Reading GLog instead of adding a
	 * listener to the launcher worker: the worker's thread is already broadcasting when FLaunchOnCommand returns. GLog calls this device
	 * from its logging thread, so members are guarded.
	 */
	class FUatOutput : public FOutputDevice
	{
	public:
		virtual ~FUatOutput()
		{
			StopListening();
		}

		void StartListening(const FString& InDeviceId)
		{
			{
				FScopeLock ScopeLock(&Lock);
				DeviceId = InDeviceId;
			}
			LastLineSeconds.store(FPlatformTime::Seconds());
			if (!bListening)
			{
				GLog->AddOutputDevice(this);
				bListening = true;
			}
		}

		void StopListening()
		{
			if (bListening)
			{
				GLog->RemoveOutputDevice(this);
				bListening = false;
			}
		}

		double GetSecondsSinceLastLine() const
		{
			return FPlatformTime::Seconds() - LastLineSeconds.load();
		}

		void ReportLastLines(FAutomationTestBase& Test)
		{
			// The last lines can still be queued in GLog
			GLog->Flush();
			TArray<FString> Lines;
			{
				// Copied out: AddInfo logs, and logging while holding Lock would re-enter Serialize
				FScopeLock ScopeLock(&Lock);
				Lines = LastLines;
			}
			Test.AddInfo(FString::Printf(TEXT("Last %d UAT output lines:"), Lines.Num()));
			for (const FString& Line : Lines)
			{
				Test.AddInfo(FString::Printf(TEXT("UAT> %s"), *Line));
			}
		}

		virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			static const FName PlayLevelCategory(TEXT("LogPlayLevel"));
			const FStringView Prefix = TEXTVIEW("UAT: ");
			const FStringView Line(Message);
			if (Category != PlayLevelCategory || !Line.StartsWith(Prefix))
			{
				return;
			}

			LastLineSeconds.store(FPlatformTime::Seconds());
			FScopeLock ScopeLock(&Lock);
			LastLines.Add(Redact(FString(Line.RightChop(Prefix.Len()))));
			if (LastLines.Num() > MaxKeptOutputLines)
			{
				LastLines.RemoveAt(0);
			}
		}

	private:
		/** Called with Lock held */
		FString Redact(const FString& Line) const
		{
			FString Result = DeviceId.IsEmpty() ? Line : Line.Replace(*DeviceId, TEXT("<device>"));
			static const FRegexPattern AddressPattern(TEXT("\\b\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}(:\\d+)?\\b"));
			FRegexMatcher Matcher(AddressPattern, Result);
			TArray<FString> Addresses;
			while (Matcher.FindNext())
			{
				Addresses.Add(Result.Mid(Matcher.GetMatchBeginning(), Matcher.GetMatchEnding() - Matcher.GetMatchBeginning()));
			}
			for (const FString& Address : Addresses)
			{
				Result.ReplaceInline(*Address, TEXT("<address>"));
			}
			return Result;
		}

		FCriticalSection Lock;
		TArray<FString> LastLines;
		FString DeviceId;
		std::atomic<double> LastLineSeconds = 0.0;
		bool bListening = false;
	};

	/** Shared between the latent commands of one test */
	struct FLaunchOnState
	{
		FReservedDevice Device;
		bool bFailed = false;

		FString DoneFilePath;
		int32 DoneSeconds = 0;
		double LaunchStartSeconds = 0.0;
		double LastHeartbeatSeconds = 0.0;
		bool bLaunchSettingsChanged = false;
		FString PreviousLaunchParameters;
		TEnumAsByte<EPlayOnBuildMode> PreviousBuildGameBeforeLaunch = EPlayOnBuildMode::PlayOnBuild_Default;
		TEnumAsByte<EPlayOnLaunchConfiguration> PreviousLaunchConfiguration = LaunchConfig_Default;
		bool bPreviousIterativeCookingForLaunchOn = false;
		TSharedRef<FUatOutput> UatOutput = MakeShared<FUatOutput>();
		/** The launcher session this test started; set once FLaunchOnCommand ran */
		TWeakPtr<ILauncherWorker> Launcher;

		/**
		 * The teardown that runs on every path: the latent commands hold the only references to the state, and the framework drops them
		 * when the test ends, times out or is aborted (FAutomationWorkerModule::StopRunningTest calls DequeueAllCommands before it stops
		 * the test). Cancel only asks the launcher's thread to stop, so this doesn't block.
		 */
		~FLaunchOnState()
		{
			const TSharedPtr<ILauncherWorker> Worker = Launcher.Pin();
			if (Worker.IsValid() && Worker->GetStatus() == ELauncherWorkerStatus::Busy)
			{
				UE_LOGF(LogLaunchOnAutomation, Display, "LaunchOn: the test ended with its Launch On session still running; canceling it");
				Worker->Cancel();
			}
		}

		void Fail(FAutomationTestBase& Test, const FString& Error)
		{
			Test.AddError(Error);
			bFailed = true;
		}
	};

	static void LogHeartbeat(FLaunchOnState& State, const TCHAR* Phase)
	{
		const double Now = FPlatformTime::Seconds();
		if (Now - State.LastHeartbeatSeconds >= HeartbeatIntervalSeconds)
		{
			State.LastHeartbeatSeconds = Now;
			UE_LOGF(LogLaunchOnAutomation, Display, "LaunchOn: %ls for %.0f s; UAT's last line was %.0f s ago",
				Phase, Now - State.LaunchStartSeconds, State.UatOutput->GetSecondsSinceLastLine());
		}
	}

	/**
	 * Waits for the hand-off file and reads the reserved device's id from it. The file is moved into place whole, so any content is
	 * the full id.
	 */
	static void AddReadHandOff(FAutomationTestBase* Test, const TSharedRef<FLaunchOnState>& State)
	{
		const double StartSeconds = FPlatformTime::Seconds();
		double LastPollSeconds = 0.0;
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([Test, State, StartSeconds, LastPollSeconds]() mutable
		{
			const double Now = FPlatformTime::Seconds();
			if (Now - LastPollSeconds < PollIntervalSeconds)
			{
				return false;
			}
			LastPollSeconds = Now;

			FString HandOffPath;
			if (!TryGetSwitch(ReservedDeviceFileSwitch, HandOffPath))
			{
				State->Fail(*Test, FString::Printf(TEXT("No -%s on the command line"), ReservedDeviceFileSwitch));
				return true;
			}

			FString Content;
			if (FPaths::FileExists(HandOffPath) && FFileHelper::LoadFileToString(Content, *HandOffPath))
			{
				Content.TrimStartAndEndInline();
				if (Content.IsEmpty())
				{
					State->Fail(*Test, FString::Printf(TEXT("The reserved device file %s is empty"), *HandOffPath));
					return true;
				}
				State->Device.RawId = MoveTemp(Content);
				Test->AddInfo(FString::Printf(TEXT("Read the reserved device's id from %s after %.0f s"), *HandOffPath, Now - StartSeconds));
				return true;
			}

			if (Now - StartSeconds >= HandOffTimeoutSeconds)
			{
				State->Fail(*Test, FString::Printf(TEXT("The reserved device file %s did not appear within %.0f s"), *HandOffPath, HandOffTimeoutSeconds));
				return true;
			}
			return false;
		}));
	}

	/** What the device lookup found, for the timeout message */
	struct FDeviceLookup
	{
		ITargetDevicePtr Device;
		FString PlatformName;
		bool bConnected = false;
		bool bAuthorized = false;
		TSharedPtr<ITargetDeviceProxy> Proxy;

		bool IsLaunchable() const
		{
			return Device.IsValid() && bConnected && bAuthorized && Proxy.IsValid() && Proxy->IsConnected() && Proxy->IsAuthorized();
		}

		FString Describe() const
		{
			if (!Device.IsValid())
			{
				return TEXT("no game target platform has a device with that id");
			}
			return FString::Printf(TEXT("found on %s: connected=%s authorized=%s; Launch On device proxy: %s"), *PlatformName,
				bConnected ? TEXT("true") : TEXT("false"), bAuthorized ? TEXT("true") : TEXT("false"),
				!Proxy.IsValid() ? TEXT("none") : (Proxy->IsConnected() && Proxy->IsAuthorized()) ? TEXT("connected and authorized") : TEXT("not connected or not authorized"));
		}
	};

	/**
	 * Finds the device by id on the game target platforms, and the device proxy Launch On sends to (LauncherWorker.cpp reads proxies);
	 * connected and authorized is the condition the Launch On menu uses to enable a device
	 */
	static FDeviceLookup LookUpDevice(const FString& RawId)
	{
		FDeviceLookup Lookup;
		for (ITargetPlatform* TargetPlatform : GetGameTargetPlatforms())
		{
			TArray<ITargetDevicePtr> Devices;
			TargetPlatform->GetAllDevices(Devices);
			for (const ITargetDevicePtr& Device : Devices)
			{
				if (Device.IsValid() && Device->GetId().GetDeviceName() == RawId)
				{
					Lookup.Device = Device;
					Lookup.PlatformName = TargetPlatform->PlatformName();
					Lookup.bConnected = Device->IsConnected();
					Lookup.bAuthorized = Device->IsAuthorized();
					break;
				}
			}
			if (Lookup.Device.IsValid())
			{
				break;
			}
		}

		if (Lookup.Device.IsValid())
		{
			if (ITargetDeviceServicesModule* Module = FModuleManager::Get().LoadModulePtr<ITargetDeviceServicesModule>(TEXT("TargetDeviceServices")))
			{
				Lookup.Proxy = Module->GetDeviceProxyManager()->FindProxyDeviceForTargetDevice(Lookup.Device->GetId().ToString());
			}
		}
		return Lookup;
	}

	/** Waits until the reserved device is launchable; fails the test if it isn't in time. */
	static void AddFindDevice(FAutomationTestBase* Test, const TSharedRef<FLaunchOnState>& State)
	{
		double StartSeconds = 0.0;
		double LastPollSeconds = 0.0;
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([Test, State, StartSeconds, LastPollSeconds]() mutable
		{
			if (State->bFailed)
			{
				return true;
			}

			const double Now = FPlatformTime::Seconds();
			if (StartSeconds == 0.0)
			{
				StartSeconds = Now;
			}
			if (Now - LastPollSeconds < PollIntervalSeconds)
			{
				return false;
			}
			LastPollSeconds = Now;

			const FDeviceLookup Lookup = LookUpDevice(State->Device.RawId);
			if (Lookup.IsLaunchable())
			{
				State->Device.PlatformName = Lookup.PlatformName;
				State->Device.LaunchOnDeviceId = Lookup.Device->GetId().ToString();
				Test->AddInfo(FString::Printf(TEXT("The reserved %s device is visible after %.0f s: make=%s model=%s os=%s"), *Lookup.PlatformName,
					Now - StartSeconds, *Lookup.Proxy->GetMake(), *Lookup.Proxy->GetModel(), *Lookup.Proxy->GetOSVersion()));
				return true;
			}

			if (Now - StartSeconds >= DeviceTimeoutSeconds)
			{
				State->Fail(*Test, FString::Printf(TEXT("The reserved device is not launchable after %.0f s: %s"), DeviceTimeoutSeconds, *Lookup.Describe()));
				return true;
			}
			return false;
		}));
	}

	static ILauncherTaskPtr FindLauncherTask(const ILauncherWorker& Worker, const TCHAR* Name)
	{
		TArray<ILauncherTaskPtr> Tasks;
		Worker.GetTasks(Tasks);
		const ILauncherTaskPtr* Task = Tasks.FindByPredicate([Name](const ILauncherTaskPtr& Candidate) { return Candidate->GetName() == Name; });
		return Task ? *Task : ILauncherTaskPtr();
	}

	static const TCHAR* LexToString(ELauncherTaskStatus::Type Status)
	{
		switch (Status)
		{
		case ELauncherTaskStatus::Busy: return TEXT("Busy");
		case ELauncherTaskStatus::Canceled: return TEXT("Canceled");
		case ELauncherTaskStatus::Completed: return TEXT("Completed");
		case ELauncherTaskStatus::Failed: return TEXT("Failed");
		case ELauncherTaskStatus::Pending: return TEXT("Pending");
		default: return TEXT("Unknown");
		}
	}

	static void ReportLauncherTasks(FAutomationTestBase& Test, const ILauncherWorker& Worker)
	{
		TArray<ILauncherTaskPtr> Tasks;
		Worker.GetTasks(Tasks);
		for (const ILauncherTaskPtr& Task : Tasks)
		{
			Test.AddInfo(FString::Printf(TEXT("Launcher task %s: %s after %.0f s"), *Task->GetName(), LexToString(Task->GetStatus()), Task->GetDuration().GetTotalSeconds()));
		}
	}

	static void RestoreLaunchSettings(FLaunchOnState& State)
	{
		if (State.bLaunchSettingsChanged)
		{
			ULevelEditorPlaySettings* PlaySettings = GetMutableDefault<ULevelEditorPlaySettings>();
			PlaySettings->AdditionalLaunchParameters = State.PreviousLaunchParameters;
			PlaySettings->BuildGameBeforeLaunch = State.PreviousBuildGameBeforeLaunch;
			PlaySettings->LaunchConfiguration = State.PreviousLaunchConfiguration;
			GetMutableDefault<UCookerSettings>()->bIterativeCookingForLaunchOn = State.bPreviousIterativeCookingForLaunchOn;
			State.bLaunchSettingsChanged = false;
		}
	}

	/**
	 * Starts the editor's Launch On to the reserved device with the launch's build step off, the way the toolbar does it after the map
	 * is open: FLaunchOnCommand (RequestPlaySession to the launcher)
	 */
	static void AddStartLaunch(FAutomationTestBase* Test, const TSharedRef<FLaunchOnState>& State)
	{
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([Test, State]()
		{
			if (State->bFailed)
			{
				return true;
			}

			// Launching saves dirty packages first, and during automation that save is canceled, which cancels the launch
			// (FLaunchOnCommand). Nothing here edits the map, so a dirty package is a failure.
			TArray<UPackage*> DirtyPackages;
			FEditorFileUtils::GetDirtyPackages(DirtyPackages);
			if (DirtyPackages.Num() > 0)
			{
				State->Fail(*Test, FString::Printf(TEXT("%d dirty packages before Launch On; launching would try to save them, which cancels the launch"), DirtyPackages.Num()));
				return true;
			}

			// Cook on the fly serves cooked data from the editor's file server; the deployed app is judged as a cooked build
			if (GetDefault<UCookerSettings>()->bCookOnTheFlyForLaunchOn)
			{
				State->Fail(*Test, TEXT("Cook on the fly for Launch On is enabled in the Cooker settings; this test doesn't support that mode"));
				return true;
			}

			ULevelEditorPlaySettings* PlaySettings = GetMutableDefault<ULevelEditorPlaySettings>();
			UCookerSettings* CookerSettings = GetMutableDefault<UCookerSettings>();
			State->PreviousLaunchParameters = PlaySettings->AdditionalLaunchParameters;
			State->PreviousBuildGameBeforeLaunch = PlaySettings->BuildGameBeforeLaunch;
			State->PreviousLaunchConfiguration = PlaySettings->LaunchConfiguration;
			State->bPreviousIterativeCookingForLaunchOn = CookerSettings->bIterativeCookingForLaunchOn;
			State->bLaunchSettingsChanged = true;
			// The Gauntlet test launches the app itself with its own command line
			PlaySettings->AdditionalLaunchParameters.Reset();
			// The game binaries come from the build the Gauntlet test installs, so no build step (PlayLevelViaLauncher.cpp: Never ->
			// DoNotBuild) that would rebuild engine tools over files an earlier step made
			PlaySettings->BuildGameBeforeLaunch = EPlayOnBuildMode::PlayOnBuild_Never;
			// Otherwise the configuration comes from the platform's Launch On setting or the project's packaging configuration
			// (PlayLevelViaLauncher.cpp, LaunchConfiguration switch), and the launch could look for binaries nobody built
			PlaySettings->LaunchConfiguration = LaunchConfig_Development;
			// An incremental cook also deploys incrementally (PlayLevelViaLauncher.cpp) and can skip the install, so the package's
			// update time would not change and the Gauntlet test's wrong-build guard would fail a good deploy
			CookerSettings->bIterativeCookingForLaunchOn = false;

			State->UatOutput->StartListening(State->Device.RawId);
			State->LaunchStartSeconds = FPlatformTime::Seconds();
			State->LastHeartbeatSeconds = State->LaunchStartSeconds;
			FLaunchOnCommand(State->Device.LaunchOnDeviceId).Update();

			// FLaunchOnCommand built the launch profile from these settings before it returned
			RestoreLaunchSettings(*State);

			if (!GEditor->LauncherWorker.IsValid())
			{
				State->Fail(*Test, TEXT("Launch On did not start a launcher session"));
				return true;
			}
			State->Launcher = GEditor->LauncherWorker;

			if (FindLauncherTask(*GEditor->LauncherWorker, TEXT("Build Task")).IsValid())
			{
				GEditor->LauncherWorker->Cancel();
				State->Fail(*Test, TEXT("Launch On started a build step although BuildGameBeforeLaunch is Never; canceled"));
				return true;
			}

			Test->AddInfo(FString::Printf(TEXT("Launch On started to the reserved %s device"), *State->Device.PlatformName));
			return true;
		}));
	}

	/** FEditorLoadMap doesn't report a failed load, so the editor world is checked before Launch On cooks it. */
	static void AddCheckMapLoaded(FAutomationTestBase* Test, const TSharedRef<FLaunchOnState>& State, const FString& MapName)
	{
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([Test, State, MapName]()
		{
			if (State->bFailed)
			{
				return true;
			}

			const UWorld* World = GEditor->GetEditorWorldContext().World();
			const FString LoadedPackage = World ? World->GetPackage()->GetName() : FString();
			const FString ExpectedPackage = FPackageName::ObjectPathToPackageName(MapName);
			if (ExpectedPackage.IsEmpty() || !LoadedPackage.Equals(ExpectedPackage, ESearchCase::IgnoreCase))
			{
				State->Fail(*Test, FString::Printf(TEXT("The editor did not load the project's default map '%s' (editor world: '%s'), so Launch On was not started"),
					*MapName, LoadedPackage.IsEmpty() ? TEXT("none") : *LoadedPackage));
			}
			return true;
		}));
	}

	enum class EVerdict : uint8
	{
		None,
		Pass,
		Fail,
		Invalid,
	};

	/**
	 * Reads the Gauntlet test's verdict on the deployed app: PASS or FAIL alone on the first line of the done file, then the reason
	 * after a FAIL (LaunchOnDoneFile.cs PassLine and FailLine; keep in sync). The file is moved into place whole, so any content is
	 * the full verdict. OutDetail is the reason, or the unexpected first line.
	 */
	static EVerdict ReadVerdict(const FString& DoneFilePath, FString& OutDetail)
	{
		OutDetail.Reset();
		FString Content;
		if (!FPaths::FileExists(DoneFilePath) || !FFileHelper::LoadFileToString(Content, *DoneFilePath))
		{
			return EVerdict::None;
		}

		Content.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
		FString FirstLine;
		if (!Content.Split(TEXT("\n"), &FirstLine, &OutDetail))
		{
			FirstLine = Content;
		}

		if (FirstLine == TEXT("PASS"))
		{
			return EVerdict::Pass;
		}
		if (FirstLine == TEXT("FAIL"))
		{
			return EVerdict::Fail;
		}
		OutDetail = FirstLine;
		return EVerdict::Invalid;
	}

	/**
	 * Waits for Launch On's deploy step (the launcher's "Deploy Task", completed when UAT reports DEPLOY COMMAND COMPLETED,
	 * LauncherWorker.cpp), then cancels the rest of the launch for AddStopLauncher to wait out. Fails on a failed or canceled step, a
	 * launcher that stopped before the deploy, the launcher deadline, UAT silence, or a verdict the Gauntlet test wrote before the
	 * deploy (it ends the run that way when it can't go on, so the cook would be wasted).
	 */
	static void AddWaitForDeploy(FAutomationTestBase* Test, const TSharedRef<FLaunchOnState>& State)
	{
		double LastPollSeconds = 0.0;
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([Test, State, LastPollSeconds]() mutable
		{
			if (State->bFailed)
			{
				return true;
			}
			LogHeartbeat(*State, TEXT("waiting for Launch On's cook, stage and deploy"));

			const TSharedPtr<ILauncherWorker> Worker = GEditor->LauncherWorker;
			if (!Worker.IsValid())
			{
				State->Fail(*Test, TEXT("The launcher session ended before Launch On deployed"));
				return true;
			}

			const double Now = FPlatformTime::Seconds();
			if (Now - LastPollSeconds >= PollIntervalSeconds)
			{
				LastPollSeconds = Now;
				FString Detail;
				const EVerdict EarlyVerdict = ReadVerdict(State->DoneFilePath, Detail);
				if (EarlyVerdict != EVerdict::None)
				{
					Worker->Cancel();
					State->Fail(*Test, FString::Printf(TEXT("The Gauntlet test wrote its verdict before Launch On deployed (%s); canceled: %s"),
						EarlyVerdict == EVerdict::Fail ? TEXT("FAIL") : EarlyVerdict == EVerdict::Pass ? TEXT("PASS") : TEXT("not PASS or FAIL"),
						Detail.IsEmpty() ? TEXT("no reason given") : *Detail));
					return true;
				}
			}

			const ILauncherTaskPtr DeployTask = FindLauncherTask(*Worker, TEXT("Deploy Task"));
			if (!DeployTask.IsValid())
			{
				ReportLauncherTasks(*Test, *Worker);
				State->Fail(*Test, TEXT("The Launch On session has no deploy step"));
				return true;
			}

			const ELauncherTaskStatus::Type DeployStatus = DeployTask->GetStatus();
			const double Elapsed = Now - State->LaunchStartSeconds;
			if (DeployStatus == ELauncherTaskStatus::Completed)
			{
				// UAT's run step comes next: on Android it clears logcat, starts the app itself and forwards the app's "Error:" lines to
				// this test as errors (AndroidPlatform.Automation.cs RunClient, PlayLevelViaLauncher.cpp HandleOutputReceived). The
				// Gauntlet test launches the app, so stop UAT before the hand-over. The deploy is done and the Zen server is the editor's,
				// so the app keeps everything it needs.
				Worker->Cancel();
				ReportLauncherTasks(*Test, *Worker);
				Test->AddInfo(FString::Printf(TEXT("Launch On deployed to the reserved %s device after %.0f s; canceling its run step"), *State->Device.PlatformName, Elapsed));
				return true;
			}

			FString Error;
			if (DeployStatus == ELauncherTaskStatus::Failed || DeployStatus == ELauncherTaskStatus::Canceled)
			{
				Error = FString::Printf(TEXT("Launch On's deploy step is %s"), LexToString(DeployStatus));
			}
			else if (Worker->GetStatus() != ELauncherWorkerStatus::Busy)
			{
				Error = FString::Printf(TEXT("The launcher stopped before Launch On deployed (deploy step %s)"), LexToString(DeployStatus));
			}
			else if (Elapsed >= LauncherTimeoutSeconds)
			{
				Worker->Cancel();
				Error = FString::Printf(TEXT("Launch On did not deploy within %.0f minutes; canceled"), LauncherTimeoutSeconds / 60.0);
			}
			else if (State->UatOutput->GetSecondsSinceLastLine() >= UatSilenceTimeoutSeconds)
			{
				Worker->Cancel();
				Error = FString::Printf(TEXT("UAT logged nothing for %.0f minutes before Launch On deployed; canceled"), UatSilenceTimeoutSeconds / 60.0);
			}
			else
			{
				return false;
			}

			ReportLauncherTasks(*Test, *Worker);
			State->UatOutput->ReportLastLines(*Test);
			State->Fail(*Test, Error);
			return true;
		}));
	}

	/**
	 * Waits until the canceled launcher has stopped, so UAT can no longer touch the device, then logs DeployedLine for the Gauntlet test.
	 * Fails if the launcher is still busy after LauncherStopTimeoutSeconds.
	 */
	static void AddStopLauncher(FAutomationTestBase* Test, const TSharedRef<FLaunchOnState>& State)
	{
		double StartSeconds = 0.0;
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([Test, State, StartSeconds]() mutable
		{
			if (State->bFailed)
			{
				return true;
			}

			const double Now = FPlatformTime::Seconds();
			if (StartSeconds == 0.0)
			{
				StartSeconds = Now;
			}

			const TSharedPtr<ILauncherWorker> Worker = GEditor->LauncherWorker;
			const ELauncherWorkerStatus::Type Status = Worker.IsValid() ? Worker->GetStatus() : ELauncherWorkerStatus::Canceled;
			if (Status != ELauncherWorkerStatus::Busy && Status != ELauncherWorkerStatus::Canceling)
			{
				UE_LOGF(LogLaunchOnAutomation, Display, "%s", DeployedLine);
				Test->AddInfo(FString::Printf(TEXT("Launch On's run step stopped after %.0f s; handed over to the Gauntlet test"), Now - StartSeconds));
				return true;
			}

			if (Now - StartSeconds >= LauncherStopTimeoutSeconds)
			{
				State->UatOutput->ReportLastLines(*Test);
				State->Fail(*Test, FString::Printf(TEXT("The canceled Launch On session did not stop within %.0f s"), LauncherStopTimeoutSeconds));
				return true;
			}
			return false;
		}));
	}

	/** Waits for the Gauntlet test's verdict on the deployed app. The deadline counts from the launch start, as the Gauntlet test sets it. */
	static void AddWaitForVerdict(FAutomationTestBase* Test, const TSharedRef<FLaunchOnState>& State)
	{
		double LastPollSeconds = 0.0;
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([Test, State, LastPollSeconds]() mutable
		{
			if (State->bFailed)
			{
				return true;
			}
			LogHeartbeat(*State, TEXT("waiting for the verdict on the deployed app"));

			const double Now = FPlatformTime::Seconds();
			if (Now - LastPollSeconds < PollIntervalSeconds)
			{
				return false;
			}
			LastPollSeconds = Now;

			FString Detail;
			switch (ReadVerdict(State->DoneFilePath, Detail))
			{
			case EVerdict::Pass:
				Test->AddInfo(TEXT("The deployed app passed the Gauntlet test's checks"));
				return true;
			case EVerdict::Fail:
				State->Fail(*Test, FString::Printf(TEXT("The deployed app failed the Gauntlet test's checks: %s"), Detail.IsEmpty() ? TEXT("no reason given") : *Detail));
				return true;
			case EVerdict::Invalid:
				State->Fail(*Test, FString::Printf(TEXT("The done file %s starts with '%s', expected PASS or FAIL"), *State->DoneFilePath, *Detail));
				return true;
			case EVerdict::None:
				break;
			}

			if (Now - State->LaunchStartSeconds >= State->DoneSeconds)
			{
				State->Fail(*Test, FString::Printf(TEXT("No verdict in %s within %d s of the launch start (-%s)"), *State->DoneFilePath, State->DoneSeconds, ClientDoneSecondsSwitch));
				return true;
			}
			return false;
		}));
	}

	/**
	 * Runs on every path once the launch started. The launcher is normally stopped before the hand-over (AddWaitForDeploy,
	 * AddStopLauncher); this cancel is the safety net for a path that failed before it.
	 */
	static void AddFinish(FAutomationTestBase* Test, const TSharedRef<FLaunchOnState>& State)
	{
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([Test, State]()
		{
			RestoreLaunchSettings(*State);
			State->UatOutput->StopListening();
			const TSharedPtr<ILauncherWorker> Worker = GEditor->LauncherWorker;
			if (Worker.IsValid() && Worker->GetStatus() == ELauncherWorkerStatus::Busy)
			{
				Test->AddInfo(TEXT("Canceling the rest of the Launch On session"));
				Worker->Cancel();
			}
			return true;
		}));
	}
}

/** Skipped unless started by the UE.LaunchOn Gauntlet test, which hands over the reserved device */
class FLaunchOnTestBase : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;

protected:
	virtual bool CanRunInEnvironment(const FString& TestParams, FString* OutReason, bool* OutWarn) const override
	{
		using namespace UE::LaunchOnTests;

		if (OutWarn)
		{
			*OutWarn = false;
		}

		FString HandOffPath;
		if (!TryGetSwitch(ReservedDeviceFileSwitch, HandOffPath))
		{
			if (OutReason)
			{
				*OutReason = FString::Printf(TEXT("%s needs -%s, the file with the device reserved for the launch; run it from the UE.LaunchOn Gauntlet test."),
					*GetBeautifiedTestName(), ReservedDeviceFileSwitch);
			}
			return false;
		}

		if (GetGameTargetPlatforms().IsEmpty())
		{
			if (OutReason)
			{
				*OutReason = FString::Printf(TEXT("%s needs a game target platform to launch on, and this editor has none."), *GetBeautifiedTestName());
			}
			return false;
		}
		return true;
	}
};

/** The editor sees the reserved device well enough to Launch On it */
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FLaunchOnDeviceIsVisibleTest, FLaunchOnTestBase, "Editor.LaunchOn.DeviceIsVisible",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter, "[LaunchOn]")

bool FLaunchOnDeviceIsVisibleTest::RunTest(const FString& Parameters)
{
	using namespace UE::LaunchOnTests;

	TSharedRef<FLaunchOnState> State = MakeShared<FLaunchOnState>();
	AddReadHandOff(this, State);
	AddFindDevice(this, State);
	return true;
}

/**
 * Launch On to the reserved device: open the project's default map without changing it, run the editor's Launch On with its build
 * step off, wait for the cook, stage and deploy, then hand over to the Gauntlet test, which launches the deployed app, judges it and
 * writes the verdict this test reports. Doesn't cover the toolbar click, the Platforms menu (its SDK check can show a dialog), the
 * launch's build step or Launch On's own run step: it is canceled after the deploy, and the Gauntlet test launches the app with the
 * command line Launch On staged in UECommandLine.txt, which is not always the one the run step passes.
 */
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FLaunchOnLaunchesOnDeviceTest, FLaunchOnTestBase, "Editor.LaunchOn.LaunchesOnDevice",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter, "[LaunchOn]")

bool FLaunchOnLaunchesOnDeviceTest::RunTest(const FString& Parameters)
{
	using namespace UE::LaunchOnTests;

	TSharedRef<FLaunchOnState> State = MakeShared<FLaunchOnState>();
	if (!TryGetSwitch(ClientDoneFileSwitch, State->DoneFilePath))
	{
		AddError(FString::Printf(TEXT("No -%s on the command line, so the verdict on the deployed app can't be read"), ClientDoneFileSwitch));
		return false;
	}
	if (!FParse::Value(FCommandLine::Get(), ClientDoneSecondsSwitch, State->DoneSeconds) || State->DoneSeconds <= 0)
	{
		AddError(FString::Printf(TEXT("No positive -%s on the command line, so the wait for the verdict has no deadline"), ClientDoneSecondsSwitch));
		return false;
	}

	AddReadHandOff(this, State);
	AddFindDevice(this, State);
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
	{
		if (State->bFailed)
		{
			return true;
		}

		// Added here, so they run after the device is found. The project's default map is small and is the map the app boots into.
		const FString DefaultMap = UGameMapsSettings::GetGameDefaultMap();
		ADD_LATENT_AUTOMATION_COMMAND(FEditorLoadMap(DefaultMap));
		AddCheckMapLoaded(this, State, DefaultMap);
		AddStartLaunch(this, State);
		AddWaitForDeploy(this, State);
		AddStopLauncher(this, State);
		AddWaitForVerdict(this, State);
		AddFinish(this, State);
		return true;
	}));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
