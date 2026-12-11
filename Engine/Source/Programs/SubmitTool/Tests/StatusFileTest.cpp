// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "TestHarness.h"
#include "TestCommon/Expectations.h"

#include "Containers/Set.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Utils/SubmitToolStatusFile.h"
#include "Utils/SubmitToolStatusRules.h"

namespace UE::SubmitTool::StatusFileTest::Private
{
	FString MakeTempDirectory()
	{
		return FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir()), TEXT("SubmitToolStatusTest"), FGuid::NewGuid().ToString(EGuidFormats::Digits));
	}

	FSubmitToolStatus MakeStatus()
	{
		FSubmitToolStatus Status;
		Status.ProcessId = 1234;
		Status.WindowHandle = 0x2A0F12;
		Status.Mode = TEXT("gui");
		Status.Provider = TEXT("Perforce");
		Status.Server = TEXT("perforce:1666");
		Status.User = TEXT("someone");
		Status.Client = TEXT("my_ws");
		Status.Change = 61584854;
		Status.StartedAt = FDateTime(2026, 12, 11, 9, 30, 0, 125);
		Status.AppState = TEXT("WaitingUserInput");
		Status.Phase = TEXT("Validating");

		FSubmitToolStatusValidator& Validator = Status.Validators.AddDefaulted_GetRef();
		Validator.Id = TEXT("ClangFormat");
		Validator.Name = TEXT("Clang-format");
		Validator.State = TEXT("Running");
		Validator.bRequired = true;
		Validator.StartedAt = FDateTime(2026, 12, 11, 9, 30, 5);
		Validator.Links.Add({ TEXT("Review"), TEXT("https://review/1") });

		FSubmitToolStatusPreflight& Preflight = Status.Preflights.AddDefaulted_GetRef();
		Preflight.HordeServer = TEXT("https://horde/");
		Preflight.JobId = TEXT("6b1c47e9");
		Preflight.Url = TEXT("https://horde/job/6b1c47e9");
		Preflight.State = TEXT("running");
		Preflight.StepsDone = 3;
		Preflight.StepsTotal = 10;
		return Status;
	}

	TSharedPtr<FJsonObject> ParseFile(const FString& InPath)
	{
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *InPath))
		{
			return nullptr;
		}
		TSharedPtr<FJsonObject> Root;
		FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root);
		return Root;
	}

	TSharedRef<FSubmitToolStatusShelf> MakeShelf(uint32 InSignature, const TCHAR* InDigest)
	{
		TSharedRef<FSubmitToolStatusShelf> Shelf = MakeShared<FSubmitToolStatusShelf>();
		Shelf->SeenAt = FDateTime(2026, 12, 11, 9, 31, 0);
		Shelf->Signature = InSignature;
		Shelf->Files.Add({ TEXT("//Fortnite/Main/A.cpp"), TEXT("edit"), TEXT("text"), InDigest });
		return Shelf;
	}
}

GROUP_TEST_CASE("StatusFileTest", "SubmitTool::FSubmitToolStatusFile::ToJson::Schema", "[SubmitTool][FSubmitToolStatusFile]")
{
	using namespace UE::SubmitTool::StatusFileTest::Private;
	const FDateTime UpdatedAt(2026, 12, 11, 9, 30, 6);
	const FString Json = FSubmitToolStatusFile::ToJson(MakeStatus(), UpdatedAt, {});

	TSharedPtr<FJsonObject> Root;
	REQUIRE(FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root));
	REQUIRE(Root.IsValid());
	CHECK(Root->GetIntegerField(TEXT("version")) == 1);
	CHECK(Root->GetIntegerField(TEXT("pid")) == 1234);
	CHECK(static_cast<uint64>(Root->GetNumberField(TEXT("hwnd"))) == 0x2A0F12ull);
	CHECK(Root->GetStringField(TEXT("mode")) == TEXT("gui"));
	CHECK(Root->GetStringField(TEXT("provider")) == TEXT("Perforce"));
	CHECK(Root->GetStringField(TEXT("client")) == TEXT("my_ws"));
	CHECK(static_cast<int64>(Root->GetNumberField(TEXT("change"))) == 61584854);
	CHECK_MESSAGE(TEXT("Times are UTC ISO-8601 with milliseconds and a Z"), Root->GetStringField(TEXT("startedAt")) == TEXT("2026-12-11T09:30:00.125Z"));
	CHECK(Root->GetStringField(TEXT("updatedAt")) == TEXT("2026-12-11T09:30:06.000Z"));
	CHECK_MESSAGE(TEXT("A live run has a null exitedAt"), Root->HasTypedField<EJson::Null>(TEXT("exitedAt")));
	CHECK(Root->HasTypedField<EJson::Null>(TEXT("revision")));
	CHECK(Root->HasTypedField<EJson::Null>(TEXT("attentionKind")));
	CHECK(Root->HasTypedField<EJson::Null>(TEXT("shelf")));
	CHECK(Root->HasTypedField<EJson::Null>(TEXT("submittedChange")));
	CHECK_MESSAGE(TEXT("A GUI or live run has no exit code"), Root->HasTypedField<EJson::Null>(TEXT("exitCode")));
	CHECK(Root->GetStringField(TEXT("phase")) == TEXT("Validating"));
	CHECK_FALSE(Root->GetBoolField(TEXT("needsAttention")));

	const TArray<TSharedPtr<FJsonValue>>& Validators = Root->GetArrayField(TEXT("validators"));
	REQUIRE(Validators.Num() == 1);
	const TSharedPtr<FJsonObject>& Validator = Validators[0]->AsObject();
	CHECK(Validator->GetStringField(TEXT("id")) == TEXT("ClangFormat"));
	CHECK(Validator->GetStringField(TEXT("state")) == TEXT("Running"));
	CHECK(Validator->GetBoolField(TEXT("required")));
	CHECK(Validator->HasTypedField<EJson::Null>(TEXT("finishedAt")));
	CHECK(Validator->GetArrayField(TEXT("links")).Num() == 1);

	const TArray<TSharedPtr<FJsonValue>>& Preflights = Root->GetArrayField(TEXT("preflights"));
	REQUIRE(Preflights.Num() == 1);
	CHECK(Preflights[0]->AsObject()->GetStringField(TEXT("jobId")) == TEXT("6b1c47e9"));
	CHECK(Preflights[0]->AsObject()->GetIntegerField(TEXT("stepsTotal")) == 10);
	CHECK(Preflights[0]->AsObject()->HasTypedField<EJson::Null>(TEXT("outcome")));
}

GROUP_TEST_CASE("StatusFileTest", "SubmitTool::FSubmitToolStatusFile::Update::WritesOnlyOnChange", "[SubmitTool][FSubmitToolStatusFile]")
{
	using namespace UE::SubmitTool::StatusFileTest::Private;
	const FString Directory = MakeTempDirectory();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().DeleteDirectory(*Directory, false, true);
	};
	const FString Path = FPaths::Combine(Directory, TEXT("1234.json"));
	FSubmitToolStatusFile File(Path);
	FSubmitToolStatus Status = MakeStatus();

	CHECK_MESSAGE(TEXT("The first update writes and creates the folder"), File.Update(Status, FDateTime(2026, 12, 11, 9, 30, 6)));
	CHECK(IFileManager::Get().FileExists(*Path));
	CHECK_MESSAGE(TEXT("No temp file is left behind"), !IFileManager::Get().FileExists(*(Path + TEXT(".tmp"))));

	CHECK_MESSAGE(TEXT("The same content is not rewritten, whatever the time"), !File.Update(Status, FDateTime(2026, 12, 11, 9, 30, 7)));
	TSharedPtr<FJsonObject> Root = ParseFile(Path);
	REQUIRE(Root.IsValid());
	CHECK(Root->GetStringField(TEXT("updatedAt")) == TEXT("2026-12-11T09:30:06.000Z"));

	Status.Validators[0].State = TEXT("Passed");
	Status.Validators[0].FinishedAt = FDateTime(2026, 12, 11, 9, 30, 8);
	CHECK_MESSAGE(TEXT("A validator state change is a change"), File.Update(Status, FDateTime(2026, 12, 11, 9, 30, 8)));
	Root = ParseFile(Path);
	REQUIRE(Root.IsValid());
	CHECK(Root->GetArrayField(TEXT("validators"))[0]->AsObject()->GetStringField(TEXT("state")) == TEXT("Passed"));
	CHECK(Root->GetStringField(TEXT("updatedAt")) == TEXT("2026-12-11T09:30:08.000Z"));
}

GROUP_TEST_CASE("StatusFileTest", "SubmitTool::FSubmitToolStatusFile::Update::ShelfComparedBySignature", "[SubmitTool][FSubmitToolStatusFile]")
{
	using namespace UE::SubmitTool::StatusFileTest::Private;
	const FString Directory = MakeTempDirectory();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().DeleteDirectory(*Directory, false, true);
	};
	const FString Path = FPaths::Combine(Directory, TEXT("1234.json"));
	FSubmitToolStatusFile File(Path);
	FSubmitToolStatus Status = MakeStatus();
	Status.Shelf = MakeShelf(7, TEXT("AAAA"));
	REQUIRE(File.Update(Status, FDateTime(2026, 12, 11, 9, 31, 0)));

	Status.Shelf = MakeShelf(7, TEXT("BBBB"));
	CHECK_MESSAGE(TEXT("The file list is compared by its signature only"), !File.Update(Status, FDateTime(2026, 12, 11, 9, 31, 1)));

	Status.Shelf = MakeShelf(8, TEXT("BBBB"));
	CHECK(File.Update(Status, FDateTime(2026, 12, 11, 9, 31, 2)));
	const TSharedPtr<FJsonObject> Root = ParseFile(Path);
	REQUIRE(Root.IsValid());
	const TSharedPtr<FJsonObject>& Shelf = Root->GetObjectField(TEXT("shelf"));
	CHECK_MESSAGE(TEXT("The written shelf has its files, not its signature"), !Shelf->HasField(TEXT("signature")));
	CHECK(Shelf->HasTypedField<EJson::Null>(TEXT("shelvedAt")));
	const TArray<TSharedPtr<FJsonValue>>& Files = Shelf->GetArrayField(TEXT("files"));
	REQUIRE(Files.Num() == 1);
	CHECK(Files[0]->AsObject()->GetStringField(TEXT("depotFile")) == TEXT("//Fortnite/Main/A.cpp"));
	CHECK(Files[0]->AsObject()->GetStringField(TEXT("digest")) == TEXT("BBBB"));
}

GROUP_TEST_CASE("StatusFileTest", "SubmitTool::FSubmitToolStatusFile::WriteExit::SetsExitedAt", "[SubmitTool][FSubmitToolStatusFile]")
{
	using namespace UE::SubmitTool::StatusFileTest::Private;
	const FString Directory = MakeTempDirectory();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().DeleteDirectory(*Directory, false, true);
	};
	const FString Path = FPaths::Combine(Directory, TEXT("1234.json"));
	FSubmitToolStatusFile File(Path);
	FSubmitToolStatus Status = MakeStatus();
	REQUIRE(File.Update(Status, FDateTime(2026, 12, 11, 9, 30, 6)));

	Status.Phase = TEXT("Submitted");
	Status.SubmittedChange = 61590000;
	Status.ExitCode = 0;
	CHECK(File.WriteExit(Status, FDateTime(2026, 12, 11, 9, 40, 0)));
	const TSharedPtr<FJsonObject> Root = ParseFile(Path);
	REQUIRE(Root.IsValid());
	CHECK(Root->GetStringField(TEXT("exitedAt")) == TEXT("2026-12-11T09:40:00.000Z"));
	CHECK(Root->GetStringField(TEXT("phase")) == TEXT("Submitted"));
	CHECK(static_cast<int64>(Root->GetNumberField(TEXT("submittedChange"))) == 61590000);
	CHECK_MESSAGE(TEXT("Exit code 0 is written, not taken for none"), Root->HasTypedField<EJson::Number>(TEXT("exitCode")));
	CHECK(Root->GetIntegerField(TEXT("exitCode")) == 0);
}

GROUP_TEST_CASE("StatusFileTest", "SubmitTool::FSubmitToolStatusFile::DeleteStaleFiles::OnlyDeadAndOld", "[SubmitTool][FSubmitToolStatusFile]")
{
	using namespace UE::SubmitTool::StatusFileTest::Private;
	const FString Directory = MakeTempDirectory();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().DeleteDirectory(*Directory, false, true);
	};
	IFileManager& FileManager = IFileManager::Get();
	const FDateTime RunStart(2026, 12, 9, 8, 0, 0, 1);
	const auto MakeFile = [&Directory, &RunStart](const TCHAR* InName)
	{
		const FString Path = FPaths::Combine(Directory, InName);
		REQUIRE(FFileHelper::SaveStringToFile(FString::Printf(TEXT("{\"version\":1,\"startedAt\":\"%s\"}"), *RunStart.ToIso8601()), *Path));
		return Path;
	};

	const FDateTime Now = FDateTime::UtcNow();
	const FDateTime TwoDaysAgo = Now - FTimespan::FromDays(2.0);
	const FString DeadOld = MakeFile(TEXT("100.json"));
	const FString AliveOld = MakeFile(TEXT("200.json"));
	const FString DeadRecent = MakeFile(TEXT("300.json"));
	const FString ReusedOld = MakeFile(TEXT("600.json"));
	const FString DeadTemp = MakeFile(TEXT("400.json.tmp"));
	const FString OldTempOfLivePid = MakeFile(TEXT("200.json.tmp"));
	const FString RecentTempOfLivePid = MakeFile(TEXT("700.json.tmp"));
	const FString NotStatus = MakeFile(TEXT("notes.json"));
	const FString OtherFile = MakeFile(TEXT("500.txt"));
	// Names a pid prefix or a number parse would take, but not the <pid>.json this class writes.
	const FString DottedName = MakeFile(TEXT("100.5.json"));
	const FString SignedName = MakeFile(TEXT("+100.json"));
	for (const FString& Path : { DeadOld, AliveOld, ReusedOld, OldTempOfLivePid, NotStatus, OtherFile, DottedName, SignedName })
	{
		FileManager.SetTimeStamp(*Path, TwoDaysAgo);
	}

	// 200 and 700 are the runs that wrote the files. 600 is alive too, but as a process that reused the pid: it only counts
	// as the run when asked without a start time, or with one at or after its own start.
	const FDateTime ReusedProcessStart = Now - FTimespan::FromHours(1.0);
	const auto IsRunAlive = [&ReusedProcessStart](uint32 InProcessId, const FDateTime& InStartedAt)
	{
		if (InProcessId == 600)
		{
			return InStartedAt == FDateTime::MinValue() || ReusedProcessStart <= InStartedAt;
		}
		return InProcessId == 200 || InProcessId == 700;
	};
	const int32 NumDeleted = FSubmitToolStatusFile::DeleteStaleFiles(Directory, IsRunAlive, Now, FTimespan::FromDays(1.0));

	CHECK(NumDeleted == 4);
	CHECK_MESSAGE(TEXT("A dead run's old file goes"), !FileManager.FileExists(*DeadOld));
	CHECK_MESSAGE(TEXT("A crashed run's file goes when another process reuses its pid"), !FileManager.FileExists(*ReusedOld));
	CHECK_MESSAGE(TEXT("A dead writer's temp file goes whatever its age"), !FileManager.FileExists(*DeadTemp));
	CHECK_MESSAGE(TEXT("An old temp file goes even when its pid runs"), !FileManager.FileExists(*OldTempOfLivePid));
	CHECK_MESSAGE(TEXT("A live run's file stays"), FileManager.FileExists(*AliveOld));
	CHECK_MESSAGE(TEXT("A live run's fresh temp file stays"), FileManager.FileExists(*RecentTempOfLivePid));
	CHECK_MESSAGE(TEXT("A recently ended run's file stays for readers"), FileManager.FileExists(*DeadRecent));
	CHECK_MESSAGE(TEXT("Files not named <pid>.json stay"), FileManager.FileExists(*NotStatus) && FileManager.FileExists(*OtherFile));
	CHECK_MESSAGE(TEXT("A name with more than digits before .json is not a run's file"), FileManager.FileExists(*DottedName) && FileManager.FileExists(*SignedName));
}

GROUP_TEST_CASE("StatusFileTest", "SubmitTool::FSubmitToolStatusFile::IsRunAlive", "[SubmitTool][FSubmitToolStatusFile]")
{
	const uint32 ProcessId = FPlatformProcess::GetCurrentProcessId();
	const FDateTime StartedAt = FSubmitToolStatusFile::GetProcessStartTime();
	CHECK_MESSAGE(TEXT("This process is the run that started at its own start time"), FSubmitToolStatusFile::IsRunAlive(ProcessId, StartedAt));
	CHECK_MESSAGE(TEXT("Without a start time only the pid counts"), FSubmitToolStatusFile::IsRunAlive(ProcessId, FDateTime::MinValue()));
	CHECK_MESSAGE(TEXT("pid 0 is never a run"), !FSubmitToolStatusFile::IsRunAlive(0, StartedAt));
#if PLATFORM_WINDOWS
	CHECK_MESSAGE(TEXT("A run that started before this process was created is not this process"), !FSubmitToolStatusFile::IsRunAlive(ProcessId, StartedAt - FTimespan::FromDays(1.0)));
	// Windows pids are multiples of 4, so this one never names a process.
	CHECK_MESSAGE(TEXT("A pid with no process is not a run"), !FSubmitToolStatusFile::IsRunAlive(0x7FFFFFFF, StartedAt));
#endif
}

GROUP_TEST_CASE("StatusFileTest", "SubmitTool::FSubmitToolStatusFile::GetProcessStartTime::NotAfterNow", "[SubmitTool][FSubmitToolStatusFile]")
{
	const FDateTime StartTime = FSubmitToolStatusFile::GetProcessStartTime();
	const FDateTime Now = FDateTime::UtcNow();
	CHECK(StartTime <= Now + FTimespan::FromMilliseconds(1.0));
	CHECK(StartTime > Now - FTimespan::FromDays(1.0));
	CHECK_MESSAGE(TEXT("Rounded to whole milliseconds, so the ISO-8601 text loses nothing"), StartTime.GetTicks() % ETimespan::TicksPerMillisecond == 0);
}

GROUP_TEST_CASE("StatusFileTest", "SubmitTool::FSubmitToolStatusRules::DerivePhase", "[SubmitTool][FSubmitToolStatusRules]")
{
	using FPhaseInputs = FSubmitToolStatusRules::FPhaseInputs;
	const auto Phase = [](ESubmitToolAppState InState, TOptional<ESubmitOutcome> InOutcome = {}, bool bInRunning = false, bool bInExternal = false, bool bInExited = false, bool bInFinishedBySubmit = true)
	{
		FPhaseInputs Inputs;
		Inputs.AppState = InState;
		Inputs.SubmitOutcome = InOutcome;
		Inputs.bValidationRunningOrQueued = bInRunning;
		Inputs.bOnlyWaitingOnExternalWork = bInExternal;
		Inputs.bExited = bInExited;
		Inputs.bFinishedBySubmit = bInFinishedBySubmit;
		return FSubmitToolStatusRules::DerivePhase(Inputs);
	};

	CHECK(Phase(ESubmitToolAppState::Initializing) == TEXT("Starting"));
	CHECK(Phase(ESubmitToolAppState::WaitingUserInput, {}, true) == TEXT("Validating"));
	CHECK_MESSAGE(TEXT("Only waiting on a preflight"), Phase(ESubmitToolAppState::WaitingUserInput, {}, true, true) == TEXT("Preflight"));
	CHECK(Phase(ESubmitToolAppState::WaitingUserInput) == TEXT("WaitingForUser"));
	CHECK(Phase(ESubmitToolAppState::P4BlockingOperation) == TEXT("Busy"));
	CHECK(Phase(ESubmitToolAppState::Submitting) == TEXT("Submitting"));
	CHECK(Phase(ESubmitToolAppState::Finished, ESubmitOutcome::Submitted) == TEXT("Submitted"));
	CHECK(Phase(ESubmitToolAppState::Errored) == TEXT("Failed"));
	CHECK_MESSAGE(TEXT("A failed submit returns to waiting for the user"), Phase(ESubmitToolAppState::WaitingUserInput, ESubmitOutcome::Failed) == TEXT("WaitingForUser"));

	CHECK(Phase(ESubmitToolAppState::Finished, ESubmitOutcome::Submitted, false, false, true) == TEXT("Submitted"));
	CHECK(Phase(ESubmitToolAppState::WaitingUserInput, {}, false, false, true) == TEXT("Closed"));
	CHECK(Phase(ESubmitToolAppState::WaitingUserInput, ESubmitOutcome::Failed, false, false, true) == TEXT("Failed"));
	CHECK(Phase(ESubmitToolAppState::Errored, {}, false, false, true) == TEXT("Failed"));
	CHECK_MESSAGE(TEXT("A dry run is not a submit"), Phase(ESubmitToolAppState::WaitingUserInput, ESubmitOutcome::DryRun, false, false, true) == TEXT("Closed"));

	CHECK_MESSAGE(TEXT("Finished from Submitting is a submit, before its outcome is reported"), Phase(ESubmitToolAppState::Finished) == TEXT("Submitted"));
	CHECK_MESSAGE(TEXT("A retry that succeeds is not held back by the failure before it"), Phase(ESubmitToolAppState::Finished, ESubmitOutcome::Failed) == TEXT("Submitted"));
	CHECK_MESSAGE(TEXT("Finished from a blocking operation is an integration request, not a submit"), Phase(ESubmitToolAppState::Finished, {}, false, false, false, false) == TEXT("IntegrationRequested"));
	CHECK(Phase(ESubmitToolAppState::Finished, {}, false, false, true, false) == TEXT("IntegrationRequested"));

	FPhaseInputs HeadlessError;
	HeadlessError.AppState = ESubmitToolAppState::WaitingUserInput;
	HeadlessError.bExited = true;
	HeadlessError.bExitedWithError = true;
	CHECK_MESSAGE(TEXT("A headless run that exits on a session error or failed submit ended Failed"), FSubmitToolStatusRules::DerivePhase(HeadlessError) == TEXT("Failed"));

	FPhaseInputs LandedWithError = HeadlessError;
	LandedWithError.SubmitOutcome = ESubmitOutcome::Submitted;
	CHECK_MESSAGE(TEXT("A change that landed stays Submitted whatever failed after it"), FSubmitToolStatusRules::DerivePhase(LandedWithError) == TEXT("Submitted"));
}

GROUP_TEST_CASE("StatusFileTest", "SubmitTool::FSubmitToolStatusRules::DeriveAttention", "[SubmitTool][FSubmitToolStatusRules]")
{
	using FAttentionInputs = FSubmitToolStatusRules::FAttentionInputs;
	FAttentionInputs Inputs;
	Inputs.Phase = TEXT("WaitingForUser");
	Inputs.FailedValidatorName = TEXT("Clang-format");
	CHECK(FSubmitToolStatusRules::DeriveAttention(Inputs).Kind == TEXT("validatorFailed"));
	CHECK(FSubmitToolStatusRules::DeriveAttention(Inputs).Reason == TEXT("Clang-format failed."));

	Inputs.ActionRequest = TEXT("Start a preflight");
	CHECK_MESSAGE(TEXT("An action the user must take outranks a failure"), FSubmitToolStatusRules::DeriveAttention(Inputs).Kind == TEXT("actionRequired"));

	Inputs.DialogTitle = TEXT("Shelve changes");
	CHECK_MESSAGE(TEXT("An open dialog outranks everything"), FSubmitToolStatusRules::DeriveAttention(Inputs).Kind == TEXT("dialog"));
	CHECK(FSubmitToolStatusRules::DeriveAttention(Inputs).Reason == TEXT("Shelve changes"));

	FAttentionInputs Ready;
	Ready.Phase = TEXT("WaitingForUser");
	Ready.bSubmittable = true;
	CHECK(FSubmitToolStatusRules::DeriveAttention(Ready).Kind == TEXT("readyToSubmit"));
	CHECK(FSubmitToolStatusRules::DeriveAttention(Ready).Reason == TEXT("Validation passed; ready to submit."));

	FAttentionInputs ReadyWithOptionalFailure = Ready;
	ReadyWithOptionalFailure.FailedValidatorName = TEXT("Robomerge Conflict Predictor");
	CHECK(FSubmitToolStatusRules::DeriveAttention(ReadyWithOptionalFailure).Kind == TEXT("readyToSubmit"));
	CHECK_MESSAGE(TEXT("A run with a failed optional validator does not claim validation passed"),
		FSubmitToolStatusRules::DeriveAttention(ReadyWithOptionalFailure).Reason == TEXT("Ready to submit; optional Robomerge Conflict Predictor failed."));

	FAttentionInputs AfterFailedSubmit = Ready;
	AfterFailedSubmit.bLastSubmitFailed = true;
	CHECK_MESSAGE(TEXT("A failed submit needs the user before a new attempt"), FSubmitToolStatusRules::DeriveAttention(AfterFailedSubmit).Kind == TEXT("error"));

	FAttentionInputs Running;
	Running.Phase = TEXT("Validating");
	Running.FailedValidatorName = TEXT("Clang-format");
	CHECK_MESSAGE(TEXT("A failure while others still run does not need the user yet"), FSubmitToolStatusRules::DeriveAttention(Running).Kind.IsEmpty());

	FAttentionInputs Errored;
	Errored.Phase = TEXT("Failed");
	CHECK(FSubmitToolStatusRules::DeriveAttention(Errored).Kind == TEXT("error"));

	FAttentionInputs Exited = Inputs;
	Exited.bExited = true;
	CHECK_MESSAGE(TEXT("An ended run needs nobody"), FSubmitToolStatusRules::DeriveAttention(Exited).Kind.IsEmpty());
}

GROUP_TEST_CASE("StatusFileTest", "SubmitTool::FSubmitToolStatusRules::LexValidatorState", "[SubmitTool][FSubmitToolStatusRules]")
{
	CHECK(FString(FSubmitToolStatusRules::LexValidatorState(EValidationStates::Not_Run, false)) == TEXT("NotRun"));
	CHECK(FString(FSubmitToolStatusRules::LexValidatorState(EValidationStates::Queued, false)) == TEXT("Queued"));
	CHECK(FString(FSubmitToolStatusRules::LexValidatorState(EValidationStates::Running, false)) == TEXT("Running"));
	CHECK(FString(FSubmitToolStatusRules::LexValidatorState(EValidationStates::Valid, false)) == TEXT("Passed"));
	CHECK(FString(FSubmitToolStatusRules::LexValidatorState(EValidationStates::Valid, true)) == TEXT("Warnings"));
	CHECK(FString(FSubmitToolStatusRules::LexValidatorState(EValidationStates::Failed, false)) == TEXT("Failed"));
	CHECK(FString(FSubmitToolStatusRules::LexValidatorState(EValidationStates::Timeout, false)) == TEXT("Failed"));
	CHECK(FString(FSubmitToolStatusRules::LexValidatorState(EValidationStates::Skipped, false)) == TEXT("Skipped"));
	CHECK(FString(FSubmitToolStatusRules::LexValidatorState(EValidationStates::Not_Applicable, false)) == TEXT("Skipped"));
	CHECK(FString(FSubmitToolStatusRules::LexValidatorState(EValidationStates::Disabled, false)) == TEXT("Skipped"));
}

#endif // WITH_LOW_LEVEL_TESTS
