// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ArtifactInstallCommand.h"

#include "ArtifactInstallerLog.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/Char.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Templates/UnrealTemplate.h"

#define LOCTEXT_NAMESPACE "ArtifactInstallCommand"

namespace UE::ArtifactInstaller::Private
{
namespace
{
constexpr double DownloadProgressIntervalSeconds = 10.0;

bool ParseNonNegativeInteger(const FString& InValue, int64 InMax, int64& OutNumber)
{
	if (InValue.IsEmpty()) { return false; }
	int64 Number = 0;
	for (const TCHAR Character : InValue)
	{
		const int64 Digit = Character - TEXT('0');
		if (Digit < 0 || Digit > 9 || Number > (InMax - Digit) / 10) { return false; }
		Number = Number * 10 + Digit;
	}
	OutNumber = Number;
	return true;
}

bool MatchesEula(const FString& InId, int32 InVersion, const FArtifactAgreement& InAgreement)
{
	return InVersion == InAgreement.Version && InId.Equals(InAgreement.Id, ESearchCase::CaseSensitive);
}

void ReportPendingAgreement(const FArtifactAgreement& InAgreement)
{
	const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("ArtifactInstaller/Agreements"));
	const FString AgreementKey = FPaths::MakeValidFileName(InAgreement.Id, TEXT('_'));
	const FString Prefix = FString::Printf(TEXT("%s-v%d-"), *AgreementKey, InAgreement.Version);
	// Different agreement IDs can sanitize to the same prefix.
	const FString Filename = FPaths::CreateTempFilename(*Directory, *Prefix, TEXT(".txt"));
	if (IFileManager::Get().MakeDirectory(*Directory, /*Tree=*/true)
		&& FFileHelper::SaveStringToFile(InAgreement.Text, *Filename, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
			&IFileManager::Get(), FILEWRITE_NoReplaceExisting))
	{
		UE_LOGF(LogArtifactInstaller, Display, "Read the required licence terms for %ls (version %d) in this file: %ls",
			*InAgreement.Id, InAgreement.Version, *Filename);
		return;
	}

	UE_LOGF(LogArtifactInstaller, Warning, "Could not save required licence %ls (version %d) to %ls. Terms follow.",
		*InAgreement.Id, InAgreement.Version, *Filename);
	UE_LOGF(LogArtifactInstaller, Display, "%ls", *InAgreement.Text);
}

bool CanPrintCommandValue(FStringView InValue)
{
	// These characters are literal inside double quotes in the editor console and common shells.
	for (const TCHAR Character : InValue)
	{
		if (FChar::IsControl(Character) || FStringView(TEXT("\"\\$`%!;")).Contains(FStringView(&Character, 1))) { return false; }
	}
	return true;
}

class FArtifactInstallCommandDriver
{
public:
	FArtifactInstallCommandDriver(EArtifactInstallCommandMode InMode, TArray<FAcceptedEula> InAcceptedEulas,
		FOnArtifactInstallCommandComplete InOnComplete)
		: Mode(InMode), AcceptedEulas(MoveTemp(InAcceptedEulas)), OnComplete(MoveTemp(InOnComplete))
	{
	}

	void SetRequest(const TSharedRef<FArtifactInstallRequest>& InRequest) { Request = InRequest; }

	void OnStateUpdate(const FArtifactInstallStatus& InStatus)
	{
		if (bFinished) { return; }
		// StartDownload can notify synchronously, including when this driver is already advancing consent.
		if (InStatus.State == EArtifactInstallState::Acquiring && InStatus.bSizeKnown) { ReportDownloadProgress(InStatus); }
		if (bDriving) { return; }
		const TSharedPtr<FArtifactInstallRequest> PinnedRequest = Request.Pin();
		if (!PinnedRequest) { return; }
		// Consent actions can synchronously notify again. Read the new state here instead of recursing.
		TGuardValue<bool> Guard(bDriving, true);
		for (;;)
		{
			const FArtifactInstallStatus& Status = PinnedRequest->GetStatus();
			switch (Status.State)
			{
			case EArtifactInstallState::AwaitingDownloadConfirmation:
				if (Mode == EArtifactInstallCommandMode::Check)
				{
					if (Status.Agreements.IsEmpty())
					{
						Finish(*PinnedRequest, EArtifactInstallCommandResult::ReadyToDownload,
							LOCTEXT("ReadyToDownload", "The manifest is ready to download."), true);
					}
					else
					{
						Finish(*PinnedRequest, EArtifactInstallCommandResult::EulaAcceptanceRequired,
							LOCTEXT("CheckAgreements", "Review and accept the required licence agreements before installing."), true);
					}
					return;
				}
				PinnedRequest->ConfirmDownloadSize();
				break;
			case EArtifactInstallState::AwaitingAgreements:
				if (!Status.bTermsChanged)
				{
					if (const FAcceptedEula* Eula = FindNextAcceptance(Status))
					{
						PinnedRequest->AcceptAgreement(Eula->Id, Eula->Version, Status.AgreementRevision);
						break;
					}
				}
				Finish(*PinnedRequest, EArtifactInstallCommandResult::EulaAcceptanceRequired,
					Status.bTermsChanged ? LOCTEXT("TermsChanged", "The required licence terms changed during the download.") : Status.StatusMessage, true);
				return;
			case EArtifactInstallState::ReadyToDownload:
				bAcquiringStarted = true;
				PinnedRequest->StartDownload();
				break;
			case EArtifactInstallState::Ready:
				Finish(*PinnedRequest, bAcquiringStarted ? EArtifactInstallCommandResult::Installed
					: EArtifactInstallCommandResult::AlreadyInstalled, Status.StatusMessage, false);
				return;
			case EArtifactInstallState::Failed:
			{
				EArtifactInstallCommandResult Result = bAcquiringStarted
					? EArtifactInstallCommandResult::InstallFailed : EArtifactInstallCommandResult::CheckFailed;
				if (Status.DiskSpaceFailure == EArtifactInstallDiskSpaceFailure::InsufficientSpace)
				{
					Result = EArtifactInstallCommandResult::InsufficientDiskSpace;
				}
				Finish(*PinnedRequest, Result, Status.FailureMessage, false);
				return;
			}
			default:
				return;
			}
		}
	}

	void OnExternalCancel()
	{
		if (bFinished) { return; }
		const TSharedPtr<FArtifactInstallRequest> PinnedRequest = Request.Pin();
		if (!PinnedRequest) { return; }
		Finish(*PinnedRequest, EArtifactInstallCommandResult::Cancelled,
			LOCTEXT("Canceled", "Artifact installation was canceled."), false);
	}

private:
	void ReportDownloadProgress(const FArtifactInstallStatus& InStatus)
	{
		const double Now = FPlatformTime::Seconds();
		const int32 TotalFiles = InStatus.FilesToDownload.Num();
		if (!NextDownloadLogTime.IsSet())
		{
			NextDownloadLogTime = Now + DownloadProgressIntervalSeconds;
			const FText Total = FormatByteSize(static_cast<uint64>(InStatus.TotalBytes));
			UE_LOGF(LogArtifactInstaller, Display, "Downloading %d %ls (%ls).", TotalFiles,
				TotalFiles == 1 ? TEXT("file") : TEXT("files"), *Total.ToString());
			return;
		}
		if (Now < NextDownloadLogTime.GetValue()) { return; }
		NextDownloadLogTime = Now + DownloadProgressIntervalSeconds;

		int32 CompletedFiles = 0;
		for (const FArtifactInstallFileStatus& File : InStatus.FilesToDownload)
		{
			if (File.bComplete) { ++CompletedFiles; }
		}
		const FText Completed = FormatByteSize(static_cast<uint64>(InStatus.CompletedBytes));
		const FText Total = FormatByteSize(static_cast<uint64>(InStatus.TotalBytes));
		if (InStatus.CompletedBytes < InStatus.TotalBytes)
		{
			const double Fraction = static_cast<double>(InStatus.CompletedBytes) / static_cast<double>(InStatus.TotalBytes);
			const int32 Percent = FMath::Min(99, FMath::TruncToInt(100.0 * Fraction));
			UE_LOGF(LogArtifactInstaller, Display, "Download progress: %ls / %ls (%d%%), %d of %d files complete.",
				*Completed.ToString(), *Total.ToString(), Percent, CompletedFiles, TotalFiles);
		}
		else
		{
			// Receiving all bytes is not the same as verifying and installing the files.
			UE_LOGF(LogArtifactInstaller, Display, "Download progress: %ls / %ls, %d of %d files complete.",
				*Completed.ToString(), *Total.ToString(), CompletedFiles, TotalFiles);
		}
	}

	const FAcceptedEula* FindNextAcceptance(const FArtifactInstallStatus& InStatus) const
	{
		return AcceptedEulas.FindByPredicate([&InStatus](const FAcceptedEula& InEula)
		{
			const auto Matches = [&InEula](const FArtifactAgreement& InAgreement)
			{
				return MatchesEula(InEula.Id, InEula.Version, InAgreement);
			};
			return InStatus.Agreements.ContainsByPredicate(Matches) && !InStatus.AcceptedAgreements.ContainsByPredicate(Matches);
		});
	}

	void Finish(FArtifactInstallRequest& InRequest, EArtifactInstallCommandResult InResult, const FText& InMessage, bool bInCancel)
	{
		bFinished = true;
		FOnArtifactInstallCommandComplete Complete = MoveTemp(OnComplete);
		const FArtifactInstallCommandOutcome Outcome{Mode, InResult, InRequest.GetStatus(), InMessage};
		if (bInCancel) { InRequest.Cancel(); }
		if (Complete) { Complete(Outcome); }
	}

	TWeakPtr<FArtifactInstallRequest> Request;
	EArtifactInstallCommandMode Mode;
	TArray<FAcceptedEula> AcceptedEulas;
	FOnArtifactInstallCommandComplete OnComplete;
	TOptional<double> NextDownloadLogTime;
	bool bAcquiringStarted = false;
	bool bDriving = false;
	bool bFinished = false;
};
}

const TCHAR* GetArtifactInstallCommandUsage()
{
	return TEXT("-Manifest=\"<asset-path>\" [-AcceptEula=\"<id>:<version>\"]...");
}

bool ParseArtifactInstallCommandArgs(const FString& InParams, FArtifactInstallCommandArgs& OutArgs, FText& OutError,
	bool bInAllowEngineArgs, EArtifactInstallCommandMode InDefaultMode)
{
	FArtifactInstallCommandArgs Args;
	Args.Mode = InDefaultMode;
	const TCHAR* Params = *InParams;
	while (*Params)
	{
		if (FChar::IsWhitespace(*Params)) { ++Params; continue; }
		FString Token;
		FString Key;
		FString Value;
		const bool bIsSwitch = *Params == TEXT('-');
		if (!FParse::Token(Params, Token, false) && bInAllowEngineArgs) { continue; }
		const bool bHasValue = Token.Split(TEXT("="), &Key, &Value);
		if (!bHasValue) { Key = MoveTemp(Token); }
		const bool bManifest = Key.Equals(TEXT("-Manifest"), ESearchCase::IgnoreCase);
		const bool bAcceptEula = Key.Equals(TEXT("-AcceptEula"), ESearchCase::IgnoreCase);
		if (Key.Equals(TEXT("-ConfirmDownloadSize"), ESearchCase::IgnoreCase))
		{
			OutError = LOCTEXT("RemovedSizeConfirmation", "-ConfirmDownloadSize is no longer supported. Use Check to review the download before installing.");
			return false;
		}
		if (bInAllowEngineArgs && Key.Equals(TEXT("-Check"), ESearchCase::IgnoreCase))
		{
			if (bHasValue || Args.Mode == EArtifactInstallCommandMode::Check)
			{
				OutError = LOCTEXT("InvalidCheck", "Specify -Check once, without a value.");
				return false;
			}
			Args.Mode = EArtifactInstallCommandMode::Check;
			continue;
		}
		if (bInAllowEngineArgs && !(bManifest || bAcceptEula)) { continue; }
		if (!bIsSwitch || !bHasValue)
		{
			OutError = LOCTEXT("InvalidArgument", "Expected an install argument in -Name=Value form.");
			return false;
		}
		if (Value.Len() >= 2 && Value[0] == TEXT('"') && Value[Value.Len() - 1] == TEXT('"'))
		{
			Value = Value.Mid(1, Value.Len() - 2);
		}
		if (Value.TrimStartAndEnd().IsEmpty() || Value.Contains(TEXT("\"")))
		{
			OutError = FText::Format(LOCTEXT("InvalidValue", "{0} requires a nonempty value with balanced quotes."), FText::AsCultureInvariant(Key));
			return false;
		}

		if (bManifest && Args.InstallOptions.ManifestPath.IsEmpty())
		{
			Args.InstallOptions.ManifestPath = MoveTemp(Value);
		}
		else if (bAcceptEula)
		{
			int32 Separator;
			int64 Version = 0;
			if (!Value.FindLastChar(TEXT(':'), Separator) || Separator == 0
				|| !ParseNonNegativeInteger(Value.Mid(Separator + 1), MAX_int32, Version) || Version == 0)
			{
				OutError = LOCTEXT("InvalidEula", "-AcceptEula requires an agreement ID and a positive version in <id>:<version> form.");
				return false;
			}
			FString Id = Value.Left(Separator);
			if (Id.TrimStartAndEnd().IsEmpty() || Args.AcceptedEulas.ContainsByPredicate([&Id](const FAcceptedEula& InEula)
				{ return Id.Equals(InEula.Id, ESearchCase::IgnoreCase); }))
			{
				OutError = LOCTEXT("InvalidEulaId", "Each -AcceptEula argument must specify a distinct, nonempty agreement ID.");
				return false;
			}
			Args.AcceptedEulas.Add({MoveTemp(Id), static_cast<int32>(Version)});
		}
		else
		{
			OutError = FText::Format(LOCTEXT("UnknownOrRepeatedArgument", "Unknown or repeated install argument: {0}."), FText::AsCultureInvariant(Key));
			return false;
		}
	}
	if (Args.InstallOptions.ManifestPath.IsEmpty())
	{
		OutError = LOCTEXT("ManifestRequired", "-Manifest is required.");
		return false;
	}
	if (Args.Mode == EArtifactInstallCommandMode::Check && !Args.AcceptedEulas.IsEmpty())
	{
		OutError = LOCTEXT("CheckDoesNotAcceptEulas", "-AcceptEula is only supported when installing.");
		return false;
	}
	Args.InstallOptions.DisplayName = LOCTEXT("DisplayName", "manifest artifacts");
	OutArgs = MoveTemp(Args);
	OutError = FText::GetEmpty();
	return true;
}

TSharedRef<FArtifactInstallRequest> CreateArtifactInstallCommandRequest(
	FArtifactInstallCommandArgs InArgs, FOnArtifactInstallCommandComplete InOnComplete)
{
	const TSharedRef<FArtifactInstallCommandDriver> Driver = MakeShared<FArtifactInstallCommandDriver>(
		InArgs.Mode, MoveTemp(InArgs.AcceptedEulas), MoveTemp(InOnComplete));
	const TSharedRef<FArtifactInstallRequest> Request = FArtifactInstaller::Get().CreateRequest(MoveTemp(InArgs.InstallOptions),
		[Driver](const FArtifactInstallStatus& InStatus) { Driver->OnStateUpdate(InStatus); }, {}).ToSharedRef();
	Driver->SetRequest(Request);
	if (!IsRunningCommandlet())
	{
		Request->OnCancelled().AddLambda([Driver]() { Driver->OnExternalCancel(); });
	}
	return Request;
}

void ReportArtifactInstallCommandOutcome(const FArtifactInstallCommandOutcome& InOutcome,
	FStringView InInstallCommandPrefix, FStringView InManifestPath)
{
	const FArtifactInstallStatus& Status = InOutcome.Status;
	switch (InOutcome.Result)
	{
	case EArtifactInstallCommandResult::AlreadyInstalled:
		UE_LOGF(LogArtifactInstaller, Display, "All artifacts in the manifest are already installed.");
		return;
	case EArtifactInstallCommandResult::Installed:
		UE_LOGF(LogArtifactInstaller, Display, "All artifacts in the manifest are ready to use.");
		return;
	case EArtifactInstallCommandResult::CheckFailed:
	case EArtifactInstallCommandResult::InstallFailed:
		ReportArtifactInstallCommandError(InOutcome.Message);
		return;
	case EArtifactInstallCommandResult::Cancelled:
		UE_LOGF(LogArtifactInstaller, Display, "%ls", *InOutcome.Message.ToString());
		return;
	case EArtifactInstallCommandResult::InsufficientDiskSpace:
		ReportArtifactInstallCommandError(InOutcome.Message);
		break;
	case EArtifactInstallCommandResult::ReadyToDownload:
		UE_LOGF(LogArtifactInstaller, Display, "%ls", *InOutcome.Message.ToString());
		break;
	case EArtifactInstallCommandResult::EulaAcceptanceRequired:
		break;
	}

	if (Status.bSizeKnown)
	{
		const FText Size = FormatByteSize(static_cast<uint64>(Status.TotalBytes));
		UE_LOGF(LogArtifactInstaller, Display, "Total download: %ls (%lld bytes).", *Size.ToString(), Status.TotalBytes);
	}
	for (const FArtifactInstallDiskSpaceStatus& Volume : Status.DestinationDiskSpace)
	{
		const FText Available = FormatByteSize(Volume.AvailableBytes);
		if (Status.DestinationDiskSpace.Num() == 1)
		{
			UE_LOGF(LogArtifactInstaller, Display, "Free space on destination volume: %ls.", *Available.ToString());
		}
		else
		{
			const FString Folder = FPaths::GetPath(Volume.DestinationPath);
			UE_LOGF(LogArtifactInstaller, Display, "Free space on the destination volume for %ls: %ls.", *Folder, *Available.ToString());
		}
	}
	if (InOutcome.Result == EArtifactInstallCommandResult::EulaAcceptanceRequired && Status.bTermsChanged)
	{
		UE_LOGF(LogArtifactInstaller, Display, "%ls", *InOutcome.Message.ToString());
	}
	bool bHasPendingAgreements = false;
	for (const FArtifactAgreement& Agreement : Status.Agreements)
	{
		if (Status.AcceptedAgreements.ContainsByPredicate([&Agreement](const FArtifactAgreement& InAccepted)
			{ return MatchesEula(InAccepted.Id, InAccepted.Version, Agreement); })) { continue; }
		bHasPendingAgreements = true;
		ReportPendingAgreement(Agreement);
	}
	if (InOutcome.Mode != EArtifactInstallCommandMode::Check && InOutcome.Result != EArtifactInstallCommandResult::EulaAcceptanceRequired) { return; }
	if (InInstallCommandPrefix.IsEmpty())
	{
		UE_LOGF(LogArtifactInstaller, Warning, "A follow-up command could not be formatted for the launch paths. Reuse the original launch arguments, omit -Check, and see the install command help for any required acceptances.");
		return;
	}
	if (!CanPrintCommandValue(InManifestPath) || Status.Agreements.ContainsByPredicate([](const FArtifactAgreement& InAgreement)
		{ return !CanPrintCommandValue(InAgreement.Id); }))
	{
		UE_LOGF(LogArtifactInstaller, Warning, "A follow-up command could not be formatted for this manifest or agreement ID. See the install command help.");
		return;
	}

	FString Command = FString::Printf(TEXT("%s -Manifest=\"%s\""), *FString(InInstallCommandPrefix), *FString(InManifestPath));
	for (const FArtifactAgreement& Agreement : Status.Agreements)
	{
		// Include prior in-request acceptances too: the next invocation may be anonymous.
		Command.Appendf(TEXT(" -AcceptEula=\"%s:%d\""), *Agreement.Id, Agreement.Version);
	}
	if (bHasPendingAgreements)
	{
		UE_LOGF(LogArtifactInstaller, Display, "Run the command below only if you have read and accept all the required licence terms:");
	}
	else
	{
		UE_LOGF(LogArtifactInstaller, Display, "To install, run:");
	}
	UE_LOGF(LogArtifactInstaller, Display, "%ls", *Command);
}

void ReportArtifactInstallCommandError(const FText& InMessage)
{
	UE_LOGF(LogArtifactInstaller, Error, "%ls", *InMessage.ToString());
}
}

#undef LOCTEXT_NAMESPACE
