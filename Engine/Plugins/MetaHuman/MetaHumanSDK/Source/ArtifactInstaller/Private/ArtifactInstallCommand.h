// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ArtifactInstaller.h"

namespace UE::ArtifactInstaller::Private
{
struct FAcceptedEula
{
	FString Id;
	int32 Version = 0;
};

enum class EArtifactInstallCommandMode : uint8
{
	Check,
	Install
};

struct FArtifactInstallCommandArgs
{
	FArtifactInstallOptions InstallOptions;
	EArtifactInstallCommandMode Mode = EArtifactInstallCommandMode::Install;
	TArray<FAcceptedEula> AcceptedEulas;
};

enum class EArtifactInstallCommandResult : uint8
{
	AlreadyInstalled,
	ReadyToDownload,
	InsufficientDiskSpace,
	EulaAcceptanceRequired,
	CheckFailed,
	Installed,
	InstallFailed,
	Cancelled
};

struct FArtifactInstallCommandOutcome
{
	EArtifactInstallCommandMode Mode = EArtifactInstallCommandMode::Install;
	EArtifactInstallCommandResult Result = EArtifactInstallCommandResult::CheckFailed;
	FArtifactInstallStatus Status;
	FText Message;
};

using FOnArtifactInstallCommandComplete = TFunction<void(const FArtifactInstallCommandOutcome&)>;

const TCHAR* GetArtifactInstallCommandUsage();

/** Commandlets can opt to ignore unrelated engine launch arguments. */
bool ParseArtifactInstallCommandArgs(const FString& InParams, FArtifactInstallCommandArgs& OutArgs, FText& OutError,
	bool bInAllowEngineArgs = false, EArtifactInstallCommandMode InDefaultMode = EArtifactInstallCommandMode::Install);

/** Returns an inactive request. Retain it before calling Start(). Use on the game thread. */
TSharedRef<FArtifactInstallRequest> CreateArtifactInstallCommandRequest(
	FArtifactInstallCommandArgs InArgs, FOnArtifactInstallCommandComplete InOnComplete);

/** Logs a human-readable result and any details needed to retry. */
void ReportArtifactInstallCommandOutcome(const FArtifactInstallCommandOutcome& InOutcome,
	FStringView InInstallCommandPrefix, FStringView InManifestPath);
void ReportArtifactInstallCommandError(const FText& InMessage);
}
