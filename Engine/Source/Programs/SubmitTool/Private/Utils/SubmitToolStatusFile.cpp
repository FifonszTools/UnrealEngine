// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubmitToolStatusFile.h"

#include "Algo/AllOf.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "Logging/SubmitToolLog.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "SubmitToolCoreUtils.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

namespace UE::SubmitTool::StatusFile::Private
{
	const TCHAR* const TempSuffix = TEXT(".tmp");

	TSharedRef<FJsonValue> MakeNull()
	{
		return MakeShared<FJsonValueNull>();
	}

	void SetTime(FJsonObject& InObject, const TCHAR* InField, const TOptional<FDateTime>& InTime)
	{
		if (InTime.IsSet())
		{
			InObject.SetStringField(InField, InTime->ToIso8601());
		}
		else
		{
			InObject.SetField(InField, MakeNull());
		}
	}

	/** An empty value is written as null, so a reader tells "none" from an empty text the same way for every optional field. */
	void SetOptionalString(FJsonObject& InObject, const TCHAR* InField, const FString& InValue)
	{
		if (InValue.IsEmpty())
		{
			InObject.SetField(InField, MakeNull());
		}
		else
		{
			InObject.SetStringField(InField, InValue);
		}
	}

	FString Serialize(const TSharedRef<FJsonObject>& InObject)
	{
		FString Text;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		FJsonSerializer::Serialize(InObject, Writer);
		return Text;
	}

	/**
	 * The status document. Without bInFullShelf the shelf's file list is replaced by its signature, which is enough to
	 * tell whether the document changed. updatedAt and exitedAt are left out when unset, for the same comparison.
	 */
	TSharedRef<FJsonObject> MakeDocument(const FSubmitToolStatus& InStatus, bool bInFullShelf, const TOptional<FDateTime>& InUpdatedAt, const TOptional<FDateTime>& InExitedAt, bool bInWithTimes)
	{
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetNumberField(TEXT("version"), FSubmitToolStatusFile::SchemaVersion);
		Root->SetNumberField(TEXT("pid"), InStatus.ProcessId);
		Root->SetNumberField(TEXT("hwnd"), static_cast<double>(InStatus.WindowHandle));
		Root->SetStringField(TEXT("mode"), InStatus.Mode);
		Root->SetStringField(TEXT("provider"), InStatus.Provider);
		Root->SetStringField(TEXT("server"), InStatus.Server);
		Root->SetStringField(TEXT("user"), InStatus.User);
		Root->SetStringField(TEXT("client"), InStatus.Client);
		Root->SetNumberField(TEXT("change"), static_cast<double>(InStatus.Change));
		SetOptionalString(*Root, TEXT("revision"), InStatus.Revision);
		Root->SetStringField(TEXT("startedAt"), InStatus.StartedAt.ToIso8601());
		if (bInWithTimes)
		{
			SetTime(*Root, TEXT("updatedAt"), InUpdatedAt);
			SetTime(*Root, TEXT("exitedAt"), InExitedAt);
		}
		Root->SetStringField(TEXT("appState"), InStatus.AppState);
		Root->SetStringField(TEXT("phase"), InStatus.Phase);
		Root->SetBoolField(TEXT("submittable"), InStatus.bSubmittable);
		Root->SetBoolField(TEXT("needsAttention"), InStatus.bNeedsAttention);
		SetOptionalString(*Root, TEXT("attentionKind"), InStatus.AttentionKind);
		SetOptionalString(*Root, TEXT("attentionReason"), InStatus.AttentionReason);

		TArray<TSharedPtr<FJsonValue>> Validators;
		Validators.Reserve(InStatus.Validators.Num());
		for (const FSubmitToolStatusValidator& Validator : InStatus.Validators)
		{
			TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
			Object->SetStringField(TEXT("id"), Validator.Id);
			Object->SetStringField(TEXT("name"), Validator.Name);
			Object->SetStringField(TEXT("state"), Validator.State);
			Object->SetBoolField(TEXT("required"), Validator.bRequired);
			SetOptionalString(*Object, TEXT("failureReason"), Validator.FailureReason);
			SetOptionalString(*Object, TEXT("message"), Validator.Message);
			SetTime(*Object, TEXT("startedAt"), Validator.StartedAt);
			SetTime(*Object, TEXT("finishedAt"), Validator.FinishedAt);
			TArray<TSharedPtr<FJsonValue>> Links;
			for (const FSubmitToolStatusLink& Link : Validator.Links)
			{
				TSharedRef<FJsonObject> LinkObject = MakeShared<FJsonObject>();
				LinkObject->SetStringField(TEXT("label"), Link.Label);
				LinkObject->SetStringField(TEXT("url"), Link.Url);
				Links.Add(MakeShared<FJsonValueObject>(MoveTemp(LinkObject)));
			}
			Object->SetArrayField(TEXT("links"), MoveTemp(Links));
			Validators.Add(MakeShared<FJsonValueObject>(MoveTemp(Object)));
		}
		Root->SetArrayField(TEXT("validators"), MoveTemp(Validators));

		TArray<TSharedPtr<FJsonValue>> Preflights;
		for (const FSubmitToolStatusPreflight& Preflight : InStatus.Preflights)
		{
			TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
			Object->SetStringField(TEXT("hordeServer"), Preflight.HordeServer);
			Object->SetStringField(TEXT("jobId"), Preflight.JobId);
			Object->SetStringField(TEXT("url"), Preflight.Url);
			Object->SetStringField(TEXT("template"), Preflight.Template);
			SetTime(*Object, TEXT("startedAt"), Preflight.StartedAt);
			Object->SetStringField(TEXT("state"), Preflight.State);
			SetOptionalString(*Object, TEXT("outcome"), Preflight.Outcome);
			Object->SetNumberField(TEXT("stepsDone"), Preflight.StepsDone);
			Object->SetNumberField(TEXT("stepsTotal"), Preflight.StepsTotal);
			Preflights.Add(MakeShared<FJsonValueObject>(MoveTemp(Object)));
		}
		Root->SetArrayField(TEXT("preflights"), MoveTemp(Preflights));

		if (InStatus.Shelf.IsValid())
		{
			const FSubmitToolStatusShelf& Shelf = *InStatus.Shelf;
			TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
			Object->SetStringField(TEXT("seenAt"), Shelf.SeenAt.ToIso8601());
			SetTime(*Object, TEXT("shelvedAt"), Shelf.ShelvedAt);
			if (bInFullShelf)
			{
				TArray<TSharedPtr<FJsonValue>> Files;
				Files.Reserve(Shelf.Files.Num());
				for (const FSubmitToolStatusShelfFile& File : Shelf.Files)
				{
					TSharedRef<FJsonObject> FileObject = MakeShared<FJsonObject>();
					FileObject->SetStringField(TEXT("depotFile"), File.DepotFile);
					FileObject->SetStringField(TEXT("action"), File.Action);
					FileObject->SetStringField(TEXT("type"), File.Type);
					FileObject->SetStringField(TEXT("digest"), File.Digest);
					Files.Add(MakeShared<FJsonValueObject>(MoveTemp(FileObject)));
				}
				Object->SetArrayField(TEXT("files"), MoveTemp(Files));
			}
			else
			{
				Object->SetNumberField(TEXT("signature"), Shelf.Signature);
				Object->SetNumberField(TEXT("fileCount"), Shelf.Files.Num());
			}
			Root->SetObjectField(TEXT("shelf"), MoveTemp(Object));
		}
		else
		{
			Root->SetField(TEXT("shelf"), MakeNull());
		}

		if (InStatus.SubmittedChange > 0)
		{
			Root->SetNumberField(TEXT("submittedChange"), static_cast<double>(InStatus.SubmittedChange));
		}
		else
		{
			Root->SetField(TEXT("submittedChange"), MakeNull());
		}

		if (InStatus.ExitCode.IsSet())
		{
			Root->SetNumberField(TEXT("exitCode"), InStatus.ExitCode.GetValue());
		}
		else
		{
			Root->SetField(TEXT("exitCode"), MakeNull());
		}
		return Root;
	}

#if PLATFORM_WINDOWS
	/** FILETIME counts 100 ns ticks since 1601-01-01 UTC. Rounded up to the millisecond, the precision of the file's times, so it is never earlier than the OS value. */
	FDateTime FileTimeToDateTimeRoundedUp(const FILETIME& InFileTime)
	{
		const int64 FileTimeTicks = (static_cast<int64>(InFileTime.dwHighDateTime) << 32) | InFileTime.dwLowDateTime;
		const int64 Ticks = FDateTime(1601, 1, 1).GetTicks() + FileTimeTicks;
		const int64 TicksPerMillisecond = ETimespan::TicksPerMillisecond;
		return FDateTime((Ticks + TicksPerMillisecond - 1) / TicksPerMillisecond * TicksPerMillisecond);
	}
#endif

	/** The startedAt of a status file, or MinValue when the file cannot be read. */
	FDateTime ReadStartedAt(const FString& InPath)
	{
		FString Text;
		TSharedPtr<FJsonObject> Root;
		FString StartedAtText;
		FDateTime StartedAt;
		if (FFileHelper::LoadFileToString(Text, *InPath, FFileHelper::EHashOptions::None, FILEREAD_Silent)
			&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) && Root.IsValid()
			&& Root->TryGetStringField(TEXT("startedAt"), StartedAtText) && FDateTime::ParseIso8601(*StartedAtText, StartedAt))
		{
			return StartedAt;
		}
		return FDateTime::MinValue();
	}

	/** Renames InTempPath over InFilePath in one step, so a reader sees the old file or the new one and never a missing or partial one. */
	bool ReplaceFile(const FString& InFilePath, const FString& InTempPath)
	{
#if PLATFORM_WINDOWS
		// IFileManager::Move deletes the target before the rename, which a file watcher reports as a delete and a create.
		return ::MoveFileExW(*InTempPath, *InFilePath, MOVEFILE_REPLACE_EXISTING) != 0;
#else
		// IFileManager::Move deletes the target first; the platform move is rename(), which replaces it in one step.
		return FPlatformFileManager::Get().GetPlatformFile().MoveFile(*InFilePath, *InTempPath);
#endif
	}
}

FSubmitToolStatusFile::FSubmitToolStatusFile(FString InFilePath)
	: FilePath(MoveTemp(InFilePath))
{
}

FString FSubmitToolStatusFile::GetDefaultDirectory()
{
	return FPaths::Combine(FSubmitToolCoreUtils::GetLocalAppDataPath(), TEXT("SubmitTool"), TEXT("Status"));
}

FString FSubmitToolStatusFile::GetDefaultFilePath(uint32 InProcessId)
{
	return FPaths::Combine(GetDefaultDirectory(), FString::Printf(TEXT("%u.json"), InProcessId));
}

FDateTime FSubmitToolStatusFile::GetProcessStartTime()
{
#if PLATFORM_WINDOWS
	FILETIME CreationTime;
	FILETIME ExitTime;
	FILETIME KernelTime;
	FILETIME UserTime;
	if (::GetProcessTimes(::GetCurrentProcess(), &CreationTime, &ExitTime, &KernelTime, &UserTime))
	{
		return UE::SubmitTool::StatusFile::Private::FileTimeToDateTimeRoundedUp(CreationTime);
	}
#endif
	return FDateTime::UtcNow();
}

bool FSubmitToolStatusFile::IsRunAlive(uint32 InProcessId, const FDateTime& InStartedAt)
{
	if (InProcessId == 0)
	{
		return false;
	}

#if PLATFORM_WINDOWS
	const HANDLE Process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, false, InProcessId);
	if (Process == nullptr)
	{
		// A process this user may not open, such as an elevated one, is running; only a missing pid means the run ended.
		return ::GetLastError() == ERROR_ACCESS_DENIED;
	}

	bool bAlive = ::WaitForSingleObject(Process, 0) == WAIT_TIMEOUT;
	FILETIME CreationTime;
	FILETIME ExitTime;
	FILETIME KernelTime;
	FILETIME UserTime;
	if (bAlive && InStartedAt != FDateTime::MinValue() && ::GetProcessTimes(Process, &CreationTime, &ExitTime, &KernelTime, &UserTime))
	{
		// A process created after the run started reuses the pid of a run that ended, by a crash or a reboot.
		bAlive = UE::SubmitTool::StatusFile::Private::FileTimeToDateTimeRoundedUp(CreationTime) <= InStartedAt;
	}
	::CloseHandle(Process);
	return bAlive;
#else
	return FPlatformProcess::IsApplicationRunning(InProcessId);
#endif
}

int32 FSubmitToolStatusFile::DeleteStaleFiles(const FString& InDirectory, TFunctionRef<bool(uint32, const FDateTime&)> InIsRunAlive, const FDateTime& InNow, const FTimespan& InMaxAge)
{
	using namespace UE::SubmitTool::StatusFile::Private;

	IFileManager& FileManager = IFileManager::Get();
	TArray<FString> FileNames;
	FileManager.FindFiles(FileNames, *FPaths::Combine(InDirectory, TEXT("*.json*")), true, false);

	int32 NumDeleted = 0;
	for (const FString& FileName : FileNames)
	{
		const bool bIsTemp = FileName.EndsWith(FString(TEXT(".json")) + TempSuffix, ESearchCase::IgnoreCase);
		if (!bIsTemp && !FileName.EndsWith(TEXT(".json"), ESearchCase::IgnoreCase))
		{
			continue;
		}

		// Only <pid>.json and <pid>.json.tmp, the names this class writes; IsNumeric would also take signs and decimal points.
		const FString ProcessIdText = FileName.LeftChop(bIsTemp ? FCString::Strlen(TEXT(".json")) + FCString::Strlen(TempSuffix) : FCString::Strlen(TEXT(".json")));
		uint32 ProcessId = 0;
		if (ProcessIdText.IsEmpty() || !Algo::AllOf(ProcessIdText, [](TCHAR InChar) { return FChar::IsDigit(InChar); }) || !LexTryParseString(ProcessId, *ProcessIdText))
		{
			continue;
		}

		const FString Path = FPaths::Combine(InDirectory, FileName);
		const FDateTime LastWrite = FileManager.GetTimeStamp(*Path);
		const bool bOld = LastWrite == FDateTime::MinValue() || LastWrite <= InNow - InMaxAge;
		// A temp file is renamed within moments of being written, so one that is old was left by a failed write.
		bool bDelete = bIsTemp && bOld;
		if (!bDelete)
		{
			// The age is checked first: it is cheap, and a recently ended run's file stays for readers whatever its pid.
			if (!bIsTemp && !bOld)
			{
				continue;
			}
			bDelete = !InIsRunAlive(ProcessId, bIsTemp ? FDateTime::MinValue() : ReadStartedAt(Path));
		}

		if (bDelete && FileManager.Delete(*Path, false, true, true))
		{
			++NumDeleted;
		}
	}
	return NumDeleted;
}

FString FSubmitToolStatusFile::ToJson(const FSubmitToolStatus& InStatus, const FDateTime& InUpdatedAt, const TOptional<FDateTime>& InExitedAt)
{
	using namespace UE::SubmitTool::StatusFile::Private;
	return Serialize(MakeDocument(InStatus, true, InUpdatedAt, InExitedAt, true));
}

FString FSubmitToolStatusFile::MakeSignature(const FSubmitToolStatus& InStatus)
{
	using namespace UE::SubmitTool::StatusFile::Private;
	return Serialize(MakeDocument(InStatus, false, {}, {}, false));
}

bool FSubmitToolStatusFile::Update(const FSubmitToolStatus& InStatus, const FDateTime& InNow)
{
	FString Signature = MakeSignature(InStatus);
	if (Signature == LastSignature)
	{
		return false;
	}

	if (!Write(InStatus, InNow, {}))
	{
		// LastSignature stays, so the next update tries again.
		return false;
	}
	LastSignature = MoveTemp(Signature);
	return true;
}

bool FSubmitToolStatusFile::WriteExit(const FSubmitToolStatus& InStatus, const FDateTime& InNow)
{
	using namespace UE::SubmitTool::StatusFile::Private;

	// There is no later update to retry at, and a reader that briefly holds the file open blocks the rename.
	constexpr int32 NumAttempts = 5;
	constexpr float RetryDelaySeconds = 0.02f;
	for (int32 Attempt = 0; Attempt < NumAttempts; ++Attempt)
	{
		if (Write(InStatus, InNow, InNow))
		{
			return true;
		}
		FPlatformProcess::Sleep(RetryDelaySeconds);
	}

	// The file keeps exitedAt null, as after a crash; readers tell it from a live run by the pid and startedAt.
	IFileManager::Get().Delete(*(FilePath + TempSuffix), false, true, true);
	UE_LOGF(LogSubmitTool, Warning, "Could not write the final state to the status file %ls.", *FilePath);
	return false;
}

bool FSubmitToolStatusFile::Write(const FSubmitToolStatus& InStatus, const FDateTime& InNow, const TOptional<FDateTime>& InExitedAt)
{
	using namespace UE::SubmitTool::StatusFile::Private;

	const FString TempPath = FilePath + TempSuffix;
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(FilePath), true);
	const bool bWritten = FFileHelper::SaveStringToFile(ToJson(InStatus, InNow, InExitedAt), *TempPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
		&& ReplaceFile(FilePath, TempPath);
	if (!bWritten)
	{
		// A reader holding the file open without delete sharing blocks the rename; the caller retries at its next update.
		UE_CLOGF(!bLoggedWriteFailure, LogSubmitTool, Warning, "Could not write the status file %ls; retrying.", *FilePath);
		UE_CLOGF(bLoggedWriteFailure, LogSubmitTool, Verbose, "Could not write the status file %ls; retrying.", *FilePath);
		bLoggedWriteFailure = true;
		return false;
	}

	bLoggedWriteFailure = false;
	return true;
}
