// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ArtifactInstallCommandlet.h"

#include "ArtifactInstallCommand.h"
#include "ArtifactInstallerLog.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/Ticker.h"
#include "CoreGlobals.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"

#define LOCTEXT_NAMESPACE "ArtifactInstallCommandlet"

namespace
{
constexpr double ArtifactInstallTimeoutSeconds = 30.0 * 60.0;

enum class EArtifactInstallExitCode : int32
{
	Success = 0,
	InvalidArguments = 2,
	ReadyToDownload = 3,
	EulaAcceptanceRequired = 4,
	CheckFailed = 5,
	TimedOut = 6,
	InsufficientDiskSpace = 7,
	InstallFailed = 8
};

EArtifactInstallExitCode GetArtifactInstallExitCode(UE::ArtifactInstaller::Private::EArtifactInstallCommandResult InResult)
{
	using UE::ArtifactInstaller::Private::EArtifactInstallCommandResult;
	switch (InResult)
	{
	case EArtifactInstallCommandResult::AlreadyInstalled:
	case EArtifactInstallCommandResult::Installed: return EArtifactInstallExitCode::Success;
	case EArtifactInstallCommandResult::ReadyToDownload: return EArtifactInstallExitCode::ReadyToDownload;
	case EArtifactInstallCommandResult::InsufficientDiskSpace: return EArtifactInstallExitCode::InsufficientDiskSpace;
	case EArtifactInstallCommandResult::EulaAcceptanceRequired: return EArtifactInstallExitCode::EulaAcceptanceRequired;
	case EArtifactInstallCommandResult::CheckFailed: return EArtifactInstallExitCode::CheckFailed;
	case EArtifactInstallCommandResult::InstallFailed: return EArtifactInstallExitCode::InstallFailed;
	case EArtifactInstallCommandResult::Cancelled: return EArtifactInstallExitCode::InstallFailed;
	}
	checkNoEntry();
	return EArtifactInstallExitCode::CheckFailed;
}

FString QuoteArtifactInstallShellPath(const FString& InPath)
{
#if PLATFORM_WINDOWS
	// cmd.exe can expand these characters even inside double quotes.
	if (InPath.Contains(TEXT("%")) || InPath.Contains(TEXT("!")) || InPath.Contains(TEXT("\""))) { return {}; }
	return FString::Printf(TEXT("\"%s\""), *InPath);
#else
	return FString::Printf(TEXT("'%s'"), *InPath.Replace(TEXT("'"), TEXT("'\\''"), ESearchCase::CaseSensitive));
#endif
}

bool IsArtifactInstallHelpRequested(const TCHAR* InParams)
{
	FString Token;
	while (*InParams)
	{
		if (!FParse::Token(InParams, Token, false)) { continue; }
		if (Token.Equals(TEXT("-help"), ESearchCase::IgnoreCase) || Token.Equals(TEXT("/help"), ESearchCase::IgnoreCase)
			|| Token == TEXT("-?") || Token == TEXT("/?"))
		{
			return true;
		}
	}
	return false;
}

FString BuildArtifactInstallCommandPrefix()
{
	FString Prefix = QuoteArtifactInstallShellPath(FPlatformProcess::ExecutablePath());
	if (Prefix.IsEmpty()) { return {}; }
	if (FPaths::IsProjectFilePathSet())
	{
		const FString ProjectPath = QuoteArtifactInstallShellPath(FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath()));
		if (ProjectPath.IsEmpty()) { return {}; }
		Prefix += TEXT(" ") + ProjectPath;
	}
	Prefix += TEXT(" -run=ArtifactInstall -unattended");

	// The manifest may live in a plugin loaded via a launch switch before -run.
	const TCHAR* Params = FCommandLine::Get();
	FString Token;
	while (*Params)
	{
		if (!FParse::Token(Params, Token, false) || !Token.StartsWith(TEXT("-Plugin="), ESearchCase::IgnoreCase)) { continue; }
		FString PluginPath;
		if (!FParse::Value(*Token, TEXT("-Plugin="), PluginPath) || PluginPath.IsEmpty()) { continue; }
		const FString QuotedPath = QuoteArtifactInstallShellPath(FPaths::ConvertRelativePathToFull(PluginPath));
		if (QuotedPath.IsEmpty()) { return {}; }
		Prefix += TEXT(" -Plugin=") + QuotedPath;
	}
	return Prefix;
}
}

UArtifactInstallCommandlet::UArtifactInstallCommandlet()
{
	IsEditor = true;
	IsClient = false;
	IsServer = false;
	LogToConsole = true;
	UseCommandletResultAsExitCode = true;
	HelpDescription = TEXT("Check or install the artifacts listed in a manifest.");
	HelpUsage = FString::Printf(TEXT("-run=ArtifactInstall -Check -Manifest=\"<asset-path>\"\n-run=ArtifactInstall %s\n"
		"Exit codes: 0 already installed or installed, 2 invalid arguments, 3 ready to download, 4 EULA acceptance required, "
		"5 check failed, 6 timeout, 7 insufficient disk space, 8 install failed."),
		UE::ArtifactInstaller::Private::GetArtifactInstallCommandUsage());
}

int32 UArtifactInstallCommandlet::Main(const FString& InParams)
{
	using namespace UE::ArtifactInstaller::Private;
	if (IsArtifactInstallHelpRequested(*InParams))
	{
		UE_LOGF(LogArtifactInstaller, Display, "%ls\n%ls", *HelpDescription, *HelpUsage);
		return static_cast<int32>(EArtifactInstallExitCode::Success);
	}

	FArtifactInstallCommandArgs Args;
	FText Error;
	if (!ParseArtifactInstallCommandArgs(InParams, Args, Error, /*bInAllowEngineArgs=*/true))
	{
		ReportArtifactInstallCommandError(Error);
		UE_LOGF(LogArtifactInstaller, Display, "%ls", *HelpUsage);
		return static_cast<int32>(EArtifactInstallExitCode::InvalidArguments);
	}

	const FString InstallPrefix = BuildArtifactInstallCommandPrefix();
	const FString ManifestPath = Args.InstallOptions.ManifestPath;
	const EArtifactInstallCommandMode Mode = Args.Mode;
	TOptional<EArtifactInstallExitCode> ExitCode;
	const TSharedRef<FArtifactInstallRequest> Request = CreateArtifactInstallCommandRequest(MoveTemp(Args),
		[&ExitCode, &InstallPrefix, &ManifestPath](const FArtifactInstallCommandOutcome& InOutcome)
		{
			ExitCode = GetArtifactInstallExitCode(InOutcome.Result);
			ReportArtifactInstallCommandOutcome(InOutcome, InstallPrefix, ManifestPath);
		});
	double LastTick = FPlatformTime::Seconds();
	const double Deadline = LastTick + ArtifactInstallTimeoutSeconds;
	Request->Start();
	while (!ExitCode.IsSet() && !IsEngineExitRequested() && Request->GetStatus().State != EArtifactInstallState::Cancelled)
	{
		const double Now = FPlatformTime::Seconds();
		if (Now >= Deadline)
		{
			Request->Cancel();
			ReportArtifactInstallCommandError(LOCTEXT("TimedOut", "Artifact installation exceeded the 30-minute commandlet timeout."));
			return static_cast<int32>(EArtifactInstallExitCode::TimedOut);
		}

		// The normal editor loop is not running. The core ticker also pumps the HTTP manager's game-thread ticker.
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		FTSTicker::GetCoreTicker().Tick(static_cast<float>(Now - LastTick));
		LastTick = Now;
		if (!ExitCode.IsSet()) { FPlatformProcess::SleepNoStats(0.01f); }
	}
	if (ExitCode.IsSet()) { return static_cast<int32>(ExitCode.GetValue()); }

	Request->Cancel();
	ReportArtifactInstallCommandError(LOCTEXT("Cancelled", "Artifact installation was cancelled before completion."));
	return static_cast<int32>(Mode == EArtifactInstallCommandMode::Check ? EArtifactInstallExitCode::CheckFailed : EArtifactInstallExitCode::InstallFailed);
}

#undef LOCTEXT_NAMESPACE
