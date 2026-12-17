// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Drives FModelInterface's Lore submit end to end with a fake LoreCore backend: the model reads the
// pending changes, validates, and StartSubmitProcess either refuses before the Submitting state or
// commits and pushes through the backend. Covers the refusal, success and push failure outcomes.

#if WITH_LOW_LEVEL_TESTS

#include "TestHarness.h"
#include "TestCommon/Expectations.h"

#include "LoreFakes.h"
#include "HAL/FileManager.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Logging/SubmitToolLog.h"
#include "Lore/LoreAttributes.h"
#include "Lore/LoreChangelistService.h"
#include "Lore/SubmitToolLore.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Models/ModelInterface.h"
#include "Models/SubmitToolUserPrefs.h"
#include "Version/AppVersion.h"

#include <atomic>

namespace LoreSubmitModelTestHelpers
{
	const TCHAR* const HeadRevision = TEXT("1111111111111111111111111111111111111111111111111111111111111111");
	const TCHAR* const NewRevision = TEXT("2222222222222222222222222222222222222222222222222222222222222222");

	// What the fake backend answers, and what it was asked; shared with its task-thread calls.
	struct FBackendScript
	{
		FString BranchName = TEXT("user/feature-tests");
		// Branch metadata the official branch walk reports for the current branch.
		FString P4Stream;
		FString P4DepotPath;
		bool bMetadataRead = true;
		std::atomic<bool> bPushSucceeds = true;
		// Heads the status reports, and whether it lists the one pending file.
		FString LocalHead = HeadRevision;
		FString RemoteHead = HeadRevision;
		bool bHasPendingFile = true;
		bool bRemoteAhead = false;
		// A commit moves the local head to NewRevision and leaves nothing pending, as Lore does.
		bool bCommitUpdatesStatus = false;
		// Branch metadata the review range reads, whether last-validated-revision is in the head's history,
		// and whether recording it succeeds (a success also moves LastValidated).
		FString LastValidated;
		FString BranchPoint;
		bool bLastValidatedInHistory = true;
		bool bRecordSucceeds = true;
		// The submit's read of last-validated-revision fails.
		bool bAnchorReadFails = false;
		// Whether the range changes a file; what a commit reports about its parent and content.
		bool bRangeHasFile = true;
		FString CommitParent;
		bool bCommitMatches = true;
		std::atomic<int32> RecordCalls = 0;
		std::atomic<int32> AnchorReads = 0;
		FString Recorded;
		std::atomic<int32> StatusCalls = 0;
		std::atomic<int32> CommitCalls = 0;
		FCriticalSection Mutex;
		TArray<FString> CommittedFiles;
		FString CommittedMessage;
		FLoreCommitOptions LastOptions;
	};

	TSharedRef<const FLoreChangelistBackend> MakeBackend(const TSharedRef<FBackendScript>& InScript)
	{
		TSharedRef<FLoreChangelistBackend> Backend = MakeShared<FLoreChangelistBackend>();
		Backend->ResolveOfficialBranch = [InScript](const FString&, const FLoreParameters&, const FLoreOfficialBranch*)
		{
			FLoreOfficialBranch Official;
			Official.bAttempted = true;
			if (!InScript->bMetadataRead)
			{
				// As the walk reports a failed metadata read: no current branch recorded.
				Official.Error = TEXT("could not read the branch metadata");
				return Official;
			}
			Official.CurrentBranch = InScript->BranchName;
			Official.CurrentP4Stream = InScript->P4Stream;
			Official.CurrentP4DepotPath = InScript->P4DepotPath;
			return Official;
		};
		Backend->QueryWorkingState = [InScript](const FString& InRootDir, const FLoreParameters&)
		{
			++InScript->StatusCalls;
			FScopeLock Lock(&InScript->Mutex);
			FLoreWorkingState State;
			State.bIsValid = true;
			State.BranchName = InScript->BranchName;
			State.BaseRevision = HeadRevision;
			State.Sync.bRemoteAnswered = true;
			State.Sync.bRemoteBranchExists = true;
			State.Sync.LocalHeadRevision = InScript->LocalHead;
			State.Sync.RemoteHeadRevision = InScript->RemoteHead;
			State.Sync.bLocalAhead = InScript->LocalHead != InScript->RemoteHead;
			State.Sync.bRemoteAhead = InScript->bRemoteAhead;
			if (InScript->bHasPendingFile)
			{
				const FString Path = FPaths::Combine(InRootDir, TEXT("Source"), TEXT("Changed.txt"));
				State.Files.Add(MakeShared<FSCFile>(Path, Path, ESCFileState::Edit, FString(), FString()));
			}
			return State;
		};
		// The workspace sits on the revision asked for, with its one file unchanged.
		Backend->QueryRevisionState = [InScript](const FString& InRootDir, const FString& InRevision, const FLoreParameters&)
		{
			FScopeLock Lock(&InScript->Mutex);
			FLoreWorkingState State;
			State.bIsValid = true;
			State.BranchName = InScript->BranchName;
			State.BaseRevision = InRevision;
			State.ParentRevision = InScript->RemoteHead;
			State.Description = TEXT("Revision title\n\nRevision body.");
			State.Sync.bRemoteAnswered = true;
			State.Sync.bRemoteBranchExists = true;
			State.Sync.LocalHeadRevision = InScript->LocalHead;
			State.Sync.RemoteHeadRevision = InScript->RemoteHead;
			State.Sync.bLocalAhead = InScript->LocalHead != InScript->RemoteHead;
			const FString Path = FPaths::Combine(InRootDir, TEXT("Source"), TEXT("Committed.txt"));
			State.Files.Add(MakeShared<FSCFile>(Path, Path, ESCFileState::Edit, FString(), FString()));
			return State;
		};
		Backend->CommitAndPush = [InScript](const FString&, const FString&, const FLoreParameters&, const TArray<FSCFileRef>& InFiles, const FString& InMessage, const FLoreCommitOptions& InOptions)
		{
			++InScript->CommitCalls;
			{
				FScopeLock Lock(&InScript->Mutex);
				for (const FSCFileRef& File : InFiles)
				{
					InScript->CommittedFiles.Add(File->GetFilename());
				}
				InScript->CommittedMessage = InMessage;
				InScript->LastOptions = InOptions;
			}
			FLoreSubmitResult Result;
			Result.bCommitted = InOptions.bCommit || InOptions.bPush;
			Result.bPushed = InOptions.bPush && InScript->bPushSucceeds;
			Result.Revision = InOptions.bCommit ? FString(NewRevision) : InOptions.ExpectedHead;
			Result.RevisionNumber = InOptions.bCommit ? 7 : 0;
			if (InOptions.bCommit)
			{
				FScopeLock Lock(&InScript->Mutex);
				Result.ParentRevision = InScript->CommitParent.IsEmpty() ? InScript->LocalHead : InScript->CommitParent;
				Result.bCommitMatchesValidated = InScript->bCommitMatches;
			}
			if (InScript->bCommitUpdatesStatus)
			{
				FScopeLock Lock(&InScript->Mutex);
				if (InOptions.bCommit)
				{
					InScript->LocalHead = NewRevision;
					InScript->bHasPendingFile = false;
				}
				if (Result.bPushed)
				{
					InScript->RemoteHead = InScript->LocalHead;
				}
			}
			if (InOptions.bPush && !Result.bPushed)
			{
				Result.Failure = ELoreSubmitFailure::Push;
				Result.Errors.Add(TEXT("push: the remote branch moved"));
			}
			return Result;
		};
		// The real range logic over the scripted metadata; the range holds one file.
		Backend->QueryReviewRange = [InScript](const FString& InRootDir, const FLoreParameters& InParameters, bool bInValidatingRevision, FLoreWorkingState& InOutState)
		{
			FScopeLock Lock(&InScript->Mutex);
			// Like the LoreCore one: with pending files the submit reads the metadata.
			if (!bInValidatingRevision && !InOutState.Files.IsEmpty())
			{
				return;
			}
			InOutState.Review.LastValidatedRevision = InScript->LastValidated;
			InOutState.Review.BranchPoint = InScript->BranchPoint;
			if (!InParameters.bReviewOnlyWithoutChanges || bInValidatingRevision)
			{
				return;
			}
			InOutState.Review = FLoreChangelistService::EvaluateReviewRange(InParameters, InOutState, InScript->bLastValidatedInHistory);
			if (InOutState.Review.bActive && !InOutState.Review.IsHeadValidated() && InScript->bRangeHasFile)
			{
				const FString Path = FPaths::Combine(InRootDir, TEXT("Source"), TEXT("InRange.txt"));
				InOutState.Files.Add(MakeShared<FSCFile>(Path, Path, ESCFileState::Edit, FString(), FString()));
			}
		};
		Backend->RecordValidatedRevision = [InScript](const FString&, const FString&, const FString& InRevision)
		{
			++InScript->RecordCalls;
			FScopeLock Lock(&InScript->Mutex);
			InScript->Recorded = InRevision;
			if (!InScript->bRecordSucceeds)
			{
				return FString(TEXT("metadata set refused"));
			}
			InScript->LastValidated = InRevision;
			return FString();
		};
		Backend->ReadValidatedAnchor = [InScript](const FString&, const FString&, FLoreReviewRange& OutRange)
		{
			++InScript->AnchorReads;
			FScopeLock Lock(&InScript->Mutex);
			OutRange.LastValidatedRevision = InScript->bAnchorReadFails ? FString() : InScript->LastValidated;
			OutRange.bLastValidatedReadFailed = InScript->bAnchorReadFails;
			OutRange.BranchPoint = InScript->BranchPoint;
		};
		return Backend;
	}

	struct FModelFixture
	{
		// InArgs come before the root and description arguments; InPrefSetup edits the user prefs the model
		// reads, InParameterSetup its parameters.
		explicit FModelFixture(const TSharedRef<FBackendScript>& InScript, const TCHAR* InArgs = TEXT("-validate -no-create-review"), TFunction<void(FSubmitToolUserPrefs&)> InPrefSetup = nullptr,
			TFunction<void(FSubmitToolParameters&)> InParameterSetup = nullptr)
			: Root(FPaths::Combine(FPlatformProcess::UserTempDir(), TEXT("SubmitToolLoreSubmitModelTest"), FGuid::NewGuid().ToString()))
		{
			FPaths::NormalizeDirectoryName(Root);
			FFileHelper::SaveStringToFile(TEXT("# test marker\n"), *FPaths::Combine(Root, TEXT(".lore"), TEXT("config.toml")));
			const FString DescriptionFile = FPaths::Combine(Root, TEXT("description.txt"));
			FFileHelper::SaveStringToFile(TEXT("Model test title\n\nModel test body.\n#rb none\n#jira none\n"), *DescriptionFile);

			// The submit completion reads the user prefs, which the app initializes before any model.
			UserPrefs = FSubmitToolUserPrefs::Initialize(FPaths::Combine(Root, TEXT("UserPrefs.ini")));
			if (InPrefSetup)
			{
				InPrefSetup(*UserPrefs);
			}
			FLoreChangelistService::SetBackendOverride(MakeBackend(InScript));
			FCommandLine::Set(*FString::Printf(TEXT("%s -root-dir=\"%s\" -description-file=\"%s\""), InArgs, *Root, *DescriptionFile));
			StateHandle = FModelInterface::OnStateChanged.AddLambda([this](const ESubmitToolAppState, const ESubmitToolAppState InTo) { States.Add(InTo); });

			FSubmitToolParameters Parameters;
			Parameters.LoreParameters.ReviewBaseBranch = TEXT("user/feature");
			if (InParameterSetup)
			{
				InParameterSetup(Parameters);
			}
			Model = MakeUnique<FModelInterface>(MoveTemp(Parameters), MakeShared<LoreTestFakes::FFakeSourceControlService>(FSubmitToolLore::ProviderName, InScript->BranchName));
		}

		~FModelFixture()
		{
			if (Model.IsValid())
			{
				CHECK_EQUALS(TEXT("model work drained before the deadline"), LoreTestFakes::DrainModel(*Model), true);
			}
			Model.Reset();
			FModelInterface::OnStateChanged.Remove(StateHandle);
			IFileManager::Get().DeleteDirectory(*Root, false, true);
		}

		// Waits for the pending changes and the validation that follows them.
		bool WaitUntilValidated()
		{
			return LoreTestFakes::PumpUntil([this]() { return FModelInterface::GetState() == ESubmitToolAppState::WaitingUserInput && Model->IsCLValid() && !Model->IsValidationRunning(); });
		}

		bool WaitUntilSubmitSettled()
		{
			return LoreTestFakes::PumpUntil([this]() { return !Model->IsLoreSubmitInFlight() && FModelInterface::GetState() != ESubmitToolAppState::Submitting; });
		}

		bool WaitUntilReady()
		{
			return LoreTestFakes::PumpUntil([this]() { return FModelInterface::GetState() == ESubmitToolAppState::WaitingUserInput && !Model->IsLoreRefreshInFlight(); });
		}

		const FLoreChangelistService& GetLoreChangelist() const
		{
			return static_cast<const FLoreChangelistService&>(*Model->GetServiceProvider()->GetService<IChangelistService>());
		}

		// Resets the process-wide state first and last; declared first so it outlives the model.
		LoreTestFakes::FScopedModelState ScopedState;
		FString Root;
		TArray<ESubmitToolAppState> States;
		FDelegateHandle StateHandle;
		TUniquePtr<FSubmitToolUserPrefs> UserPrefs;
		TUniquePtr<FModelInterface> Model;
	};
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::Submit commits and pushes the validated files", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	FModelFixture Fixture(Script);
	REQUIRE(Fixture.Model->IsLoreMode());
	REQUIRE(Fixture.WaitUntilValidated());
	CHECK_EQUALS(TEXT("pending changes read"), Script->StatusCalls.load() > 0, true);

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled before the deadline"), Fixture.WaitUntilSubmitSettled(), true);

	CHECK_EQUALS(TEXT("one commit and push"), Script->CommitCalls.load(), 1);
	CHECK_EQUALS(TEXT("entered Submitting"), Fixture.States.Contains(ESubmitToolAppState::Submitting), true);
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	CHECK_EQUALS_SENSITIVE(TEXT("committed revision"), Fixture.Model->GetLoreCommittedRevision(), FString(NewRevision));
	CHECK_EQUALS(TEXT("nothing left unpushed"), Fixture.Model->GetLoreUnpushedRevision(), FString());
	FScopeLock Lock(&Script->Mutex);
	REQUIRE(Script->CommittedFiles.Num() == 1);
	CHECK_EQUALS(TEXT("the validated file is the committed file"), Script->CommittedFiles[0].EndsWith(TEXT("Source/Changed.txt"), ESearchCase::CaseSensitive), true);
	CHECK_EQUALS(TEXT("message is the description"), Script->CommittedMessage.StartsWith(TEXT("Model test title\n")), true);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::A refused submit never commits and never enters Submitting", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	Script->bRemoteAhead = true;
	Script->RemoteHead = NewRevision;
	FModelFixture Fixture(Script);
	REQUIRE(Fixture.WaitUntilValidated());

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("settled"), Fixture.WaitUntilSubmitSettled(), true);

	CHECK_EQUALS(TEXT("no commit"), Script->CommitCalls.load(), 0);
	CHECK_EQUALS(TEXT("never Submitting"), Fixture.States.Contains(ESubmitToolAppState::Submitting), false);
	CHECK_EQUALS(TEXT("still waiting for input"), FModelInterface::GetState() == ESubmitToolAppState::WaitingUserInput, true);
	CHECK_EQUALS(TEXT("no revision"), Fixture.Model->GetLoreCommittedRevision(), FString());
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::Any branch commits, whatever its name or metadata", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	// Server-side branch protection decides whether the push lands; SubmitTool does not judge the branch.
	struct FBranchCase
	{
		const TCHAR* Branch;
		const TCHAR* P4Stream;
		bool bMetadataRead;
	};
	for (const FBranchCase& Case : { FBranchCase{ TEXT("main"), TEXT(""), true }, FBranchCase{ TEXT("Release-1.0"), TEXT(""), true },
		FBranchCase{ TEXT("other/feature"), TEXT(""), true }, FBranchCase{ TEXT("with/stream"), TEXT("//Depot/Main"), true },
		FBranchCase{ TEXT("metadata/unread"), TEXT(""), false } })
	{
		const TCHAR* Branch = Case.Branch;
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		Script->BranchName = Branch;
		Script->P4Stream = Case.P4Stream;
		Script->bMetadataRead = Case.bMetadataRead;
		FModelFixture Fixture(Script);
		REQUIRE(Fixture.WaitUntilValidated());

		Fixture.Model->StartSubmitProcess(true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: settled"), Branch), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: one commit and push"), Branch), Script->CommitCalls.load(), 1);
		CHECK_EQUALS_SENSITIVE(*FString::Printf(TEXT("%s: committed revision"), Branch), Fixture.Model->GetLoreCommittedRevision(), FString(NewRevision));
	}
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::A failed push keeps the commit and does not finish", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	Script->bPushSucceeds = false;
	FModelFixture Fixture(Script);
	REQUIRE(Fixture.WaitUntilValidated());

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled before the deadline"), Fixture.WaitUntilSubmitSettled(), true);

	CHECK_EQUALS(TEXT("one commit and push"), Script->CommitCalls.load(), 1);
	CHECK_EQUALS(TEXT("entered Submitting"), Fixture.States.Contains(ESubmitToolAppState::Submitting), true);
	CHECK_EQUALS(TEXT("not finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, false);
	CHECK_EQUALS_SENSITIVE(TEXT("committed revision kept"), Fixture.Model->GetLoreCommittedRevision(), FString(NewRevision));
	CHECK_EQUALS_SENSITIVE(TEXT("reported unpushed"), Fixture.Model->GetLoreUnpushedRevision(), FString(NewRevision));
	CHECK_EQUALS(TEXT("failed at the push"), Fixture.GetLoreChangelist().GetLastSubmitResult().Failure == ELoreSubmitFailure::Push, true);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::The hint after a failed push names SubmitTool, not the lore CLI", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	Script->bPushSucceeds = false;
	FModelFixture Fixture(Script);
	REQUIRE(Fixture.WaitUntilValidated());

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled before the deadline"), Fixture.WaitUntilSubmitSettled(), true);
	const FString Hint = FLoreChangelistService::BuildPushHint(Fixture.GetLoreChangelist().GetLastSubmitResult().Revision);
	CHECK_EQUALS(TEXT("hint names -revision"), Hint.Contains(FString::Printf(TEXT("-revision %s"), NewRevision)), true);
	CHECK_EQUALS(TEXT("no lore push hint"), Hint.Contains(TEXT("'lore push'")), false);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::A headless submit pushes whatever the GUI choices saved", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	// No -no-create-review: the saved change request choice would apply if the prefs were read.
	FModelFixture Fixture(Script, TEXT("-validate"), [](FSubmitToolUserPrefs& InPrefs)
	{
		InPrefs.LorePushOnSubmit = ESubmitToolPrefChoice::Off;
		InPrefs.LoreCreateReviewOnSubmit = ESubmitToolPrefChoice::On;
	});
	REQUIRE(Fixture.WaitUntilValidated());
	CHECK_EQUALS(TEXT("push on"), Fixture.Model->GetLorePushOnSubmit(), true);
	CHECK_EQUALS(TEXT("change request from config"), Fixture.Model->GetLoreReviewChoice().Source == ELoreReviewChoiceSource::Config, true);
	CHECK_EQUALS(TEXT("config default off"), Fixture.Model->GetLoreReviewChoice().bCreateReview, false);

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled before the deadline"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("one commit"), Script->CommitCalls.load(), 1);
	FScopeLock Lock(&Script->Mutex);
	CHECK_EQUALS(TEXT("asked to push"), Script->LastOptions.bPush, true);
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	CHECK_EQUALS(TEXT("nothing left unpushed"), Fixture.Model->GetLoreUnpushedRevision(), FString());
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::-commit-only commits without pushing or a change request", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	FModelFixture Fixture(Script, TEXT("-validate -commit-only"));
	REQUIRE(Fixture.WaitUntilValidated());
	CHECK_EQUALS(TEXT("push off"), Fixture.Model->GetLorePushOnSubmit(), false);
	CHECK_EQUALS(TEXT("no change request"), Fixture.Model->GetLoreReviewChoice().bCreateReview, false);

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled before the deadline"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("one commit"), Script->CommitCalls.load(), 1);
	FScopeLock Lock(&Script->Mutex);
	CHECK_EQUALS(TEXT("not asked to push"), Script->LastOptions.bPush, false);
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	CHECK_EQUALS_SENSITIVE(TEXT("committed locally"), Fixture.Model->GetLoreUnpushedRevision(), FString(NewRevision));
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::A headless submit pushes earlier local revisions with its commit", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	Script->LocalHead = TEXT("3333333333333333333333333333333333333333333333333333333333333333");
	FModelFixture Fixture(Script);
	REQUIRE(Fixture.WaitUntilValidated());

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled before the deadline"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("one commit and push"), Script->CommitCalls.load(), 1);
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	CHECK_EQUALS(TEXT("earlier revisions reported"), Fixture.GetLoreChangelist().GetLastSubmitPushesEarlierRevisions(), true);
	CHECK_EQUALS_SENSITIVE(TEXT("remote head before the push"), Fixture.GetLoreChangelist().GetLastSubmitRemoteHead(), FString(HeadRevision));
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::-revision of the unpushed local head validates it and pushes it without a commit", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	Script->LocalHead = NewRevision;
	FModelFixture Fixture(Script, *FString::Printf(TEXT("-validate -no-create-review -revision=%s"), NewRevision));
	REQUIRE(Fixture.WaitUntilValidated());
	CHECK_EQUALS(TEXT("push-only"), Fixture.Model->IsLorePushOnly(), true);
	CHECK_EQUALS(TEXT("not the GUI push"), Fixture.Model->IsLorePushWithoutChanges(), false);

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled before the deadline"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("one push"), Script->CommitCalls.load(), 1);
	{
		FScopeLock Lock(&Script->Mutex);
		CHECK_EQUALS(TEXT("no commit"), Script->LastOptions.bCommit, false);
		CHECK_EQUALS(TEXT("push"), Script->LastOptions.bPush, true);
		CHECK_EQUALS_SENSITIVE(TEXT("expects the validated head"), Script->LastOptions.ExpectedHead, FString(NewRevision));
	}
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	CHECK_EQUALS(TEXT("pushed"), Fixture.GetLoreChangelist().GetLastSubmitResult().bPushed, true);
	CHECK_EQUALS_SENSITIVE(TEXT("pushed the head"), Fixture.GetLoreChangelist().GetLastSubmitResult().Revision, FString(NewRevision));
	// The fake revision's parent is the remote head: nothing else went out.
	CHECK_EQUALS(TEXT("no earlier revisions"), Fixture.GetLoreChangelist().GetLastSubmitPushesEarlierRevisions(), false);
	CHECK_EQUALS(TEXT("description is still the revision's message"), Fixture.Model->GetCLDescription().StartsWith(TEXT("Revision title\n\nRevision body.")), true);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::-revision that is not the local head, or already pushed, is refused", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	struct FCase
	{
		const TCHAR* Name;
		const TCHAR* LocalHead;
		const TCHAR* Refusal;
	};
	for (const FCase& Case : { FCase{ TEXT("not the head"), TEXT("3333333333333333333333333333333333333333333333333333333333333333"), TEXT("is not the local head") },
		FCase{ TEXT("already pushed"), HeadRevision, TEXT("nothing to push") } })
	{
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		Script->LocalHead = Case.LocalHead;
		const TCHAR* Revision = FCString::Strcmp(Case.LocalHead, HeadRevision) == 0 ? HeadRevision : NewRevision;
		FModelFixture Fixture(Script, *FString::Printf(TEXT("-validate -no-create-review -revision=%s"), Revision));
		REQUIRE(Fixture.WaitUntilValidated());

		Fixture.Model->StartSubmitProcess(true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: settled"), Case.Name), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: nothing pushed"), Case.Name), Script->CommitCalls.load(), 0);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: never Submitting"), Case.Name), Fixture.States.Contains(ESubmitToolAppState::Submitting), false);
		CHECK_MESSAGE(*FString::Printf(TEXT("%s: '%s'"), Case.Name, *Fixture.Model->GetLastLoreSubmitRefusal()), Fixture.Model->GetLastLoreSubmitRefusal().Contains(Case.Refusal));
	}
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::Headless with no pending files errors and names the -revision to push", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	Script->LocalHead = NewRevision;
	Script->bHasPendingFile = false;
	FModelFixture Fixture(Script);
	REQUIRE(LoreTestFakes::PumpUntil([]() { return FModelInterface::GetState() == ESubmitToolAppState::Errored; }));
	CHECK_EQUALS(TEXT("no GUI push headless"), Fixture.Model->IsLorePushOnly(), false);
	CHECK_EQUALS(TEXT("names the -revision"), Fixture.GetLoreChangelist().GetSubmitRefusalReason().Contains(FString::Printf(TEXT("-revision %s"), NewRevision)), true);
	CHECK_EQUALS(TEXT("nothing pushed"), Script->CommitCalls.load(), 0);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::The GUI Push publishes local revisions when nothing is pending", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	Script->LocalHead = NewRevision;
	Script->bHasPendingFile = false;
	// No -validate: the GUI model, with -test-mode answering its dialogs.
	FModelFixture Fixture(Script, TEXT("-test-mode -no-create-review"), [](FSubmitToolUserPrefs& InPrefs) { InPrefs.LorePushOnSubmit = ESubmitToolPrefChoice::Off; });
	REQUIRE(Fixture.WaitUntilReady());
	CHECK_EQUALS(TEXT("GUI push offered"), Fixture.Model->IsLorePushWithoutChanges(), true);
	CHECK_EQUALS(TEXT("no auto-submit"), Fixture.Model->CanAutoSubmit(), false);
	CHECK_EQUALS(TEXT("something to push"), Fixture.Model->IsLoreNothingToCommitOrPush(), false);

	Fixture.Model->StartLorePush();
	CHECK_EQUALS(TEXT("settled"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("one push"), Script->CommitCalls.load(), 1);
	{
		FScopeLock Lock(&Script->Mutex);
		CHECK_EQUALS(TEXT("no commit"), Script->LastOptions.bCommit, false);
		CHECK_EQUALS(TEXT("push despite the Commit mode"), Script->LastOptions.bPush, true);
		CHECK_EQUALS_SENSITIVE(TEXT("pushes the local head"), Script->LastOptions.ExpectedHead, FString(NewRevision));
	}
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	CHECK_EQUALS(TEXT("earlier revisions reported"), Fixture.GetLoreChangelist().GetLastSubmitPushesEarlierRevisions(), true);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::After a commit whose push failed, the main button pushes that commit", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	Script->bPushSucceeds = false;
	Script->bCommitUpdatesStatus = true;
	// No -validate: the GUI model, with -test-mode answering its dialogs.
	FModelFixture Fixture(Script, TEXT("-test-mode -no-create-review"), [](FSubmitToolUserPrefs& InPrefs) { InPrefs.LorePushOnSubmit = ESubmitToolPrefChoice::On; });
	REQUIRE(Fixture.WaitUntilValidated());
	REQUIRE(Fixture.Model->GetLorePushOnSubmit());

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("one commit and push"), Script->CommitCalls.load(), 1);
	CHECK_EQUALS(TEXT("not finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, false);
	CHECK_EQUALS(TEXT("ready again"), Fixture.WaitUntilReady(), true);
	CHECK_EQUALS(TEXT("status shows the commit: nothing pending"), Fixture.GetLoreChangelist().GetFilesInCL().IsEmpty(), true);
	CHECK_EQUALS(TEXT("main button offers Push"), Fixture.Model->IsLorePushWithoutChanges(), true);

	// What the main button runs (SSubmitToolWidget's submit click).
	Script->bPushSucceeds = true;
	if (Fixture.Model->IsLorePushWithoutChanges())
	{
		Fixture.Model->StartLorePush();
	}
	else
	{
		Fixture.Model->StartSubmitProcess();
	}
	CHECK_EQUALS(TEXT("push settled"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("pushed"), Script->CommitCalls.load(), 2);
	{
		FScopeLock Lock(&Script->Mutex);
		CHECK_EQUALS(TEXT("no second commit"), Script->LastOptions.bCommit, false);
		CHECK_EQUALS(TEXT("push"), Script->LastOptions.bPush, true);
		CHECK_EQUALS_SENSITIVE(TEXT("pushes the commit"), Script->LastOptions.ExpectedHead, FString(NewRevision));
	}
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::After a push refused because the remote moved, a sync brings Push back", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	Script->bPushSucceeds = false;
	Script->bCommitUpdatesStatus = true;
	FModelFixture Fixture(Script, TEXT("-test-mode -no-create-review"), [](FSubmitToolUserPrefs& InPrefs) { InPrefs.LorePushOnSubmit = ESubmitToolPrefChoice::On; });
	REQUIRE(Fixture.WaitUntilValidated());

	// The remote moves after the last status read, so the push is refused.
	{
		FScopeLock Lock(&Script->Mutex);
		Script->RemoteHead = TEXT("4444444444444444444444444444444444444444444444444444444444444444");
		Script->bRemoteAhead = true;
	}
	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("one commit and push"), Script->CommitCalls.load(), 1);
	CHECK_EQUALS(TEXT("submit disabled while diverged"), LoreTestFakes::PumpUntil([&Fixture]() { return FModelInterface::GetState() == ESubmitToolAppState::Errored && !Fixture.Model->IsLoreRefreshInFlight(); }), true);
	CHECK_EQUALS(TEXT("no Push while the remote is ahead"), Fixture.Model->IsLorePushWithoutChanges(), false);

	// lore sync merges the remote head into a new local head; no file is left pending.
	{
		FScopeLock Lock(&Script->Mutex);
		Script->LocalHead = TEXT("5555555555555555555555555555555555555555555555555555555555555555");
		Script->bRemoteAhead = false;
	}
	Fixture.Model->UpdateCLFromP4Async();
	CHECK_EQUALS(TEXT("ready again after the sync"), Fixture.WaitUntilReady(), true);
	CHECK_EQUALS(TEXT("main button offers Push"), Fixture.Model->IsLorePushWithoutChanges(), true);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::A GUI Push refused because the remote moved stops offering Push", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	Script->LocalHead = NewRevision;
	Script->bHasPendingFile = false;
	Script->bPushSucceeds = false;
	FModelFixture Fixture(Script, TEXT("-test-mode -no-create-review"));
	REQUIRE(Fixture.WaitUntilReady());
	REQUIRE(Fixture.Model->IsLorePushWithoutChanges());

	{
		FScopeLock Lock(&Script->Mutex);
		Script->RemoteHead = TEXT("4444444444444444444444444444444444444444444444444444444444444444");
		Script->bRemoteAhead = true;
	}
	Fixture.Model->StartLorePush();
	CHECK_EQUALS(TEXT("push settled"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("one push"), Script->CommitCalls.load(), 1);
	CHECK_EQUALS(TEXT("submit disabled while diverged"), LoreTestFakes::PumpUntil([&Fixture]() { return FModelInterface::GetState() == ESubmitToolAppState::Errored && !Fixture.Model->IsLoreRefreshInFlight(); }), true);
	CHECK_EQUALS(TEXT("Push no longer offered"), Fixture.Model->IsLorePushWithoutChanges(), false);
}

namespace LoreSubmitModelTestHelpers
{
	using LoreTestFakes::FFakeLoreWebApiTransport;

	// Turns the tag attributes on and sends their requests to InTransport.
	TFunction<void(FSubmitToolParameters&)> EnableTagAttributes(const TSharedRef<FFakeLoreWebApiTransport>& InTransport)
	{
		return [InTransport](FSubmitToolParameters& InParameters)
		{
			InParameters.LoreParameters.bWriteTagAttributes = true;
			InParameters.LoreParameters.WebApiUrl = TEXT("https://web-api.example.com/rpc");
			InParameters.LoreParameters.RepositoryId = FString::ChrN(32, TEXT('9'));
			InParameters.LoreParameters.AttributeMaxAttempts = 1;
			FLoreAttributeService::SetTransportOverride(InTransport, LoreTestFakes::FFakeLoreWebApiAccess::MakeResolver(LoreTestFakes::FFakeLoreWebApiAccess::Make(TEXT("test-user"), {})));
		};
	}

	FString SentRevision(const FFakeLoreWebApiTransport& InTransport, int32 InIndex)
	{
		FString Revision;
		const TSharedPtr<FJsonObject>& Json = InTransport.Calls.IsValidIndex(InIndex) ? InTransport.Calls[InIndex].Json : nullptr;
		const TSharedPtr<FJsonObject>* Subject = nullptr;
		const TSharedPtr<FJsonObject>* RevisionSubject = nullptr;
		if (Json.IsValid() && Json->TryGetObjectField(TEXT("subject"), Subject) && (*Subject)->TryGetObjectField(TEXT("revision"), RevisionSubject))
		{
			(*RevisionSubject)->TryGetStringField(TEXT("revisionId"), Revision);
		}
		return Revision;
	}

	TArray<FLoreAttribute> SentAttributes(const FFakeLoreWebApiTransport& InTransport, int32 InIndex)
	{
		TArray<FLoreAttribute> Attributes;
		FLoreAttributeMapper::ParseAttributes(InTransport.Calls.IsValidIndex(InIndex) ? InTransport.Calls[InIndex].Json : nullptr, Attributes);
		return Attributes;
	}

	TArray<FString> ValuesOf(const TArray<FLoreAttribute>& InAttributes, const TCHAR* InName)
	{
		const FLoreAttribute* Found = InAttributes.FindByPredicate([InName](const FLoreAttribute& Attribute) { return Attribute.Name.Equals(InName, ESearchCase::CaseSensitive); });
		return Found != nullptr ? Found->Values : TArray<FString>();
	}
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::Attributes::A pushed submit records the commit message's tags on the pushed revision", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
	Transport->Queue(200, TEXT("{\"attributes\":[]}"));
	FModelFixture Fixture(Script, TEXT("-validate -no-create-review"), nullptr, EnableTagAttributes(Transport));
	REQUIRE(Fixture.WaitUntilValidated());

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled before the deadline"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	REQUIRE(Transport->Calls.Num() == 1);
	CHECK_EQUALS_SENSITIVE(TEXT("SetAttributes"), Transport->Method(0), FString(TEXT("SetAttributes")));
	CHECK_EQUALS_SENSITIVE(TEXT("on the pushed revision"), SentRevision(*Transport, 0), FString(NewRevision));
	const TArray<FLoreAttribute> Sent = SentAttributes(*Transport, 0);
	CHECK_EQUALS(TEXT("rb"), ValuesOf(Sent, TEXT("rb")) == TArray<FString>{ TEXT("none") }, true);
	CHECK_EQUALS(TEXT("jira"), ValuesOf(Sent, TEXT("jira")) == TArray<FString>{ TEXT("none") }, true);
	CHECK_EQUALS_SENSITIVE(TEXT("submittool passed with this version"), FString::Join(ValuesOf(Sent, TEXT("submittool")), TEXT(",")), FLoreAttributeMapper::SanitizeValue(FString(FLoreAttributeMapper::PassedPrefix) + FAppVersion::GetVersion()));
	CHECK_EQUALS(TEXT("the tags stay in the commit message"), Script->CommittedMessage.Contains(TEXT("#submittool ")), true);
	CHECK_EQUALS(TEXT("phase over"), Fixture.GetLoreChangelist().IsAttributePhaseInFlight(), false);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::Attributes::A failed attribute write still finishes the submit", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
	Transport->Queue(400, TEXT("{\"code\":\"failed_precondition\",\"message\":\"ATTRIBUTEs aren't available here yet\"}"));
	FModelFixture Fixture(Script, TEXT("-validate -no-create-review"), nullptr, EnableTagAttributes(Transport));
	REQUIRE(Fixture.WaitUntilValidated());

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled before the deadline"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("one request"), Transport->Calls.Num(), 1);
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	CHECK_EQUALS(TEXT("pushed"), Fixture.GetLoreChangelist().GetLastSubmitResult().bPushed, true);
	const TSharedPtr<FLoreAttributeService> Attributes = Fixture.Model->GetServiceProvider()->GetService<FLoreAttributeService>();
	REQUIRE(Attributes.IsValid());
	CHECK_EQUALS(TEXT("reported as not written"), Attributes->GetLastOutcome().IsSuccess(), false);
	CHECK_EQUALS(TEXT("with the server's text"), Attributes->GetLastOutcome().Revision.Error.Contains(TEXT("aren't available here yet")), true);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::Attributes::Which submits record tags", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	{
		// The commit stays local and still gets them: they wait for its push.
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
		Transport->Queue(200, TEXT("{}"));
		FModelFixture Fixture(Script, TEXT("-validate -commit-only"), nullptr, EnableTagAttributes(Transport));
		REQUIRE(Fixture.WaitUntilValidated());
		Fixture.Model->StartSubmitProcess(true);
		CHECK_EQUALS(TEXT("commit-only: settled"), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(TEXT("commit-only: one request"), Transport->Calls.Num(), 1);
		CHECK_EQUALS_SENSITIVE(TEXT("commit-only: on the unpushed revision"), SentRevision(*Transport, 0), FString(NewRevision));
	}
	{
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		Script->bPushSucceeds = false;
		TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
		FModelFixture Fixture(Script, TEXT("-validate -no-create-review"), nullptr, EnableTagAttributes(Transport));
		REQUIRE(Fixture.WaitUntilValidated());
		Fixture.Model->StartSubmitProcess(true);
		CHECK_EQUALS(TEXT("failed push: settled"), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(TEXT("failed push: nothing recorded"), Transport->Calls.Num(), 0);
	}
	{
		// -revision validated the revision it pushes.
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		Script->LocalHead = NewRevision;
		TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
		Transport->Queue(200, TEXT("{}"));
		FModelFixture Fixture(Script, *FString::Printf(TEXT("-validate -no-create-review -revision=%s"), NewRevision), nullptr, EnableTagAttributes(Transport));
		REQUIRE(Fixture.WaitUntilValidated());
		Fixture.Model->StartSubmitProcess(true);
		CHECK_EQUALS(TEXT("-revision: settled"), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(TEXT("-revision: one request"), Transport->Calls.Num(), 1);
		CHECK_EQUALS_SENSITIVE(TEXT("-revision: on the validated revision"), SentRevision(*Transport, 0), FString(NewRevision));
		CHECK_EQUALS(TEXT("-revision: passed"), ValuesOf(SentAttributes(*Transport, 0), TEXT("submittool")).Num(), 1);
	}
	{
		// The GUI Push validated nothing.
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		Script->LocalHead = NewRevision;
		Script->bHasPendingFile = false;
		TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
		FModelFixture Fixture(Script, TEXT("-test-mode -no-create-review"), nullptr, EnableTagAttributes(Transport));
		REQUIRE(Fixture.WaitUntilReady());
		REQUIRE(Fixture.Model->IsLorePushWithoutChanges());
		Fixture.Model->StartLorePush();
		CHECK_EQUALS(TEXT("GUI push: settled"), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(TEXT("GUI push: pushed"), Script->CommitCalls.load(), 1);
		CHECK_EQUALS(TEXT("GUI push: nothing recorded"), Transport->Calls.Num(), 0);
	}
	{
		// Off by default.
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
		FModelFixture Fixture(Script, TEXT("-validate -no-create-review"), nullptr, [Transport](FSubmitToolParameters& InParameters)
		{
			EnableTagAttributes(Transport)(InParameters);
			InParameters.LoreParameters.bWriteTagAttributes = false;
		});
		REQUIRE(Fixture.WaitUntilValidated());
		Fixture.Model->StartSubmitProcess(true);
		CHECK_EQUALS(TEXT("off: settled"), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(TEXT("off: finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
		CHECK_EQUALS(TEXT("off: nothing sent"), Transport->Calls.Num(), 0);
	}
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::Attributes::A failed change request step still records the tags and finishes the submit", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
	TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
	Transport->Queue(200, TEXT("{\"attributes\":[]}"));
	// No base branch: the change request fails before any request, without a server.
	FModelFixture Fixture(Script, TEXT("-validate"), nullptr, [Transport](FSubmitToolParameters& InParameters)
	{
		EnableTagAttributes(Transport)(InParameters);
		InParameters.LoreParameters.bCreateReviewOnSubmit = true;
		InParameters.LoreParameters.ReviewBaseBranch.Reset();
	});
	REQUIRE(Fixture.WaitUntilValidated());
	REQUIRE(Fixture.Model->GetLoreReviewChoice().bCreateReview);

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("submit settled before the deadline"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	const TSharedPtr<IReviewService> Review = Fixture.Model->GetServiceProvider()->GetService<IReviewService>();
	REQUIRE(Review.IsValid());
	CHECK_EQUALS(TEXT("change request attempted"), Review->GetLastOutcome().bAttempted, true);
	CHECK_EQUALS(TEXT("change request failed"), Review->GetLastOutcome().bSucceeded, false);
	REQUIRE(Transport->Calls.Num() == 1);
	CHECK_EQUALS_SENSITIVE(TEXT("on the pushed revision"), SentRevision(*Transport, 0), FString(NewRevision));
	CHECK_EQUALS(TEXT("phase over"), Fixture.GetLoreChangelist().IsAttributePhaseInFlight(), false);
}

namespace LoreSubmitModelTestHelpers
{
	const TCHAR* const OtherRevision = TEXT("3333333333333333333333333333333333333333333333333333333333333333");
	const TCHAR* const BranchPointRevision = TEXT("4444444444444444444444444444444444444444444444444444444444444444");

	// Records last-validated-revision after a validated commit or push.
	void EnableRecording(FSubmitToolParameters& InParameters)
	{
		InParameters.LoreParameters.bRecordLastValidatedRevision = true;
	}

	// Change request only submits with recording on, over a Web API whose lists find nothing and whose creates answer #7.
	TFunction<void(FSubmitToolParameters&)> EnableReviewOnly(const TSharedRef<FFakeLoreWebApiTransport>& InTransport)
	{
		return [InTransport](FSubmitToolParameters& InParameters)
		{
			EnableRecording(InParameters);
			InParameters.LoreParameters.bReviewOnlyWithoutChanges = true;
			InParameters.LoreParameters.RangeChangeArguments = TEXT("-Filter={BaseRevision},{Revision}");
			InParameters.LoreParameters.WebApiUrl = TEXT("https://web-api.example.com/rpc");
			InParameters.LoreParameters.RepositoryId = FString::ChrN(32, TEXT('9'));
			InTransport->AnswerMethod(TEXT("ListChangeRequests"), 200, TEXT("{}"));
			InTransport->AnswerMethod(TEXT("CreateChangeRequest"), 200, TEXT("{\"changeRequest\": {\"id\": \"01a1d307-8a52-71ea-aed6-000000000007\", \"sequence\": \"7\", \"state\": \"CHANGE_REQUEST_STATE_OPEN\"}}"));
			FCrowdReviewService::SetTransportOverride(InTransport, LoreTestFakes::FFakeLoreWebApiAccess::MakeResolver(LoreTestFakes::FFakeLoreWebApiAccess::Make(FString::ChrN(32, TEXT('1')),
				{ { TEXT("user/feature-tests"), FString::ChrN(32, TEXT('c')) }, { TEXT("user/feature"), FString::ChrN(32, TEXT('d')) } })));
		};
	}

	// Nothing pending, the pushed head NewRevision, HeadRevision its last validated revision.
	TSharedRef<FBackendScript> MakeReviewOnlyScript()
	{
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		Script->bHasPendingFile = false;
		Script->LocalHead = NewRevision;
		Script->RemoteHead = NewRevision;
		Script->LastValidated = HeadRevision;
		Script->BranchPoint = BranchPointRevision;
		return Script;
	}

	int32 FindCall(const FFakeLoreWebApiTransport& InTransport, const TCHAR* InMethod)
	{
		return InTransport.Methods().IndexOfByKey(FString(InMethod));
	}
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::ReviewOnly::Nothing to commit or push validates the revisions since the last validated one and only creates the change request", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeReviewOnlyScript();
	TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
	FModelFixture Fixture(Script, TEXT("-validate -create-review"), nullptr, EnableReviewOnly(Transport));
	REQUIRE(Fixture.WaitUntilValidated());
	CHECK_EQUALS(TEXT("review only"), Fixture.Model->IsLoreReviewOnly(), true);
	CHECK_EQUALS(TEXT("with validation"), Fixture.Model->IsLoreReviewWithoutValidation(), false);
	CHECK_EQUALS(TEXT("auto-submit"), Fixture.Model->CanAutoSubmit(), true);
	CHECK_EQUALS_SENSITIVE(TEXT("range base"), Fixture.GetLoreChangelist().GetReviewRange().BaseRevision, FString(HeadRevision));
	REQUIRE(Fixture.Model->GetFilesInCL().Num() == 1);
	CHECK_EQUALS(TEXT("the range's files are the files to validate"), Fixture.Model->GetFilesInCL()[0]->GetFilename().EndsWith(TEXT("Source/InRange.txt")), true);
	CHECK_EQUALS(TEXT("nothing to commit or push with range files"), Fixture.Model->IsLoreNothingToCommitOrPush(), true);

	Fixture.Model->StartSubmitProcess(true);
	CHECK_EQUALS(TEXT("settled"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	CHECK_EQUALS(TEXT("one head check"), Script->CommitCalls.load(), 1);
	{
		FScopeLock Lock(&Script->Mutex);
		CHECK_EQUALS(TEXT("no commit, no push"), !Script->LastOptions.bCommit && !Script->LastOptions.bPush, true);
		CHECK_EQUALS_SENSITIVE(TEXT("checks the validated head"), Script->LastOptions.ExpectedHead, FString(NewRevision));
		CHECK_EQUALS_SENSITIVE(TEXT("head recorded"), Script->Recorded, FString(NewRevision));
	}
	CHECK_EQUALS(TEXT("one record"), Script->RecordCalls.load(), 1);
	CHECK_EQUALS_SENSITIVE(TEXT("result names the record"), Fixture.GetLoreChangelist().GetLastSubmitResult().RecordedValidatedRevision, FString(NewRevision));
	CHECK_EQUALS(TEXT("review only submit"), Fixture.GetLoreChangelist().GetLastSubmitReviewOnly(), true);
	const int32 Create = FindCall(*Transport, TEXT("CreateChangeRequest"));
	REQUIRE(Create != INDEX_NONE);
	CHECK_EQUALS_SENSITIVE(TEXT("title from the description"), Transport->StringField(Create, TEXT("title")), FString(TEXT("Model test title")));
	CHECK_EQUALS_SENSITIVE(TEXT("compares the branch"), Transport->StringField(Create, TEXT("compareBranchId")), FString::ChrN(32, TEXT('c')));
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::ReviewOnly::A head already validated only creates the change request", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeReviewOnlyScript();
	Script->LastValidated = NewRevision;
	TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
	FModelFixture Fixture(Script, TEXT("-validate -create-review"), nullptr, EnableReviewOnly(Transport));
	REQUIRE(Fixture.WaitUntilReady());
	CHECK_EQUALS(TEXT("nothing to validate"), Fixture.Model->IsLoreReviewWithoutValidation(), true);
	CHECK_EQUALS(TEXT("no auto-submit"), Fixture.Model->CanAutoSubmit(), false);
	CHECK_EQUALS(TEXT("no files"), Fixture.Model->GetFilesInCL().IsEmpty(), true);

	Fixture.Model->StartSubmitProcess(/*bSkipShelfDialog*/ true);
	CHECK_EQUALS(TEXT("settled"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	CHECK_EQUALS(TEXT("one head check"), Script->CommitCalls.load(), 1);
	CHECK_EQUALS(TEXT("nothing recorded"), Script->RecordCalls.load(), 0);
	CHECK_EQUALS(TEXT("change request created"), FindCall(*Transport, TEXT("CreateChangeRequest")) != INDEX_NONE, true);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::ReviewOnly::A dry run with nothing to validate makes no change request", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	for (const bool bHeadValidated : { true, false })
	{
		const TCHAR* Case = bHeadValidated ? TEXT("head validated") : TEXT("range without files");
		TSharedRef<FBackendScript> Script = MakeReviewOnlyScript();
		if (bHeadValidated)
		{
			Script->LastValidated = NewRevision;
		}
		else
		{
			Script->bRangeHasFile = false;
		}
		TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
		FModelFixture Fixture(Script, TEXT("-validate -dry-run -create-review"), nullptr, EnableReviewOnly(Transport));
		TOptional<ESubmitOutcome> Outcome;
		Fixture.Model->SubmitFinishedCallback.AddLambda([&Outcome](const FSubmitResult& InResult) { Outcome = InResult.Outcome; });
		REQUIRE(Fixture.WaitUntilReady());
		REQUIRE(Fixture.Model->IsLoreReviewWithoutValidation());
		// The GUI Push entry has no dry run handling; StartSubmitProcess takes this state.
		Fixture.Model->StartLorePush();
		CHECK_EQUALS(*FString::Printf(TEXT("%s: the push entry ignores it"), Case), FModelInterface::GetState() == ESubmitToolAppState::WaitingUserInput, true);

		Fixture.Model->StartSubmitProcess(/*bSkipShelfDialog*/ true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: settled"), Case), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: dry run outcome"), Case), Outcome.IsSet() && Outcome.GetValue() == ESubmitOutcome::DryRun, true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: no head check"), Case), Script->CommitCalls.load(), 0);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: nothing recorded"), Case), Script->RecordCalls.load(), 0);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: no change request"), Case), FindCall(*Transport, TEXT("CreateChangeRequest")), INDEX_NONE);
	}
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::ReviewOnly::The GUI makes the change request whatever the remembered mode", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	for (const bool bHeadless : { false, true })
	{
		const TCHAR* Mode = bHeadless ? TEXT("headless") : TEXT("GUI");
		TSharedRef<FBackendScript> Script = MakeReviewOnlyScript();
		Script->LastValidated = NewRevision;
		TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
		// No -validate: the GUI model, with -test-mode answering its dialogs.
		FModelFixture Fixture(Script, bHeadless ? TEXT("-validate -no-create-review") : TEXT("-test-mode -no-create-review"),
			[](FSubmitToolUserPrefs& InPrefs) { InPrefs.LorePushOnSubmit = ESubmitToolPrefChoice::Off; }, EnableReviewOnly(Transport));
		REQUIRE(Fixture.WaitUntilValidated());
		CHECK_EQUALS(*FString::Printf(TEXT("%s: nothing to commit or push"), Mode), Fixture.Model->IsLoreNothingToCommitOrPush(), true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: remembered choice kept"), Mode), Fixture.Model->GetLoreReviewChoice().bCreateReview, false);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: change request for the submit"), Mode), Fixture.Model->GetLoreCreateReviewForSubmit(), !bHeadless);

		// The widget's main button passes false; headless passes true.
		Fixture.Model->StartSubmitProcess(/*bSkipShelfDialog*/ bHeadless);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: settled"), Mode), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: change request created"), Mode), FindCall(*Transport, TEXT("CreateChangeRequest")) != INDEX_NONE, !bHeadless);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: refusal"), Mode), Fixture.Model->GetLastLoreSubmitRefusal().Contains(TEXT("nothing to commit or push")), bHeadless);
	}
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::ReviewOnly::A range that changes no file records the head and only creates the change request", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeReviewOnlyScript();
	Script->bRangeHasFile = false;
	TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
	FModelFixture Fixture(Script, TEXT("-validate -create-review"), nullptr, EnableReviewOnly(Transport));
	REQUIRE(Fixture.WaitUntilReady());
	CHECK_EQUALS(TEXT("head not validated"), Fixture.GetLoreChangelist().GetReviewRange().IsHeadValidated(), false);
	CHECK_EQUALS(TEXT("nothing to validate"), Fixture.Model->IsLoreReviewWithoutValidation(), true);
	CHECK_EQUALS(TEXT("never errored"), Fixture.States.Contains(ESubmitToolAppState::Errored), false);

	Fixture.Model->StartSubmitProcess(/*bSkipShelfDialog*/ true);
	CHECK_EQUALS(TEXT("settled"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
	CHECK_EQUALS(TEXT("one record"), Script->RecordCalls.load(), 1);
	{
		FScopeLock Lock(&Script->Mutex);
		CHECK_EQUALS_SENSITIVE(TEXT("head recorded"), Script->Recorded, FString(NewRevision));
	}
	CHECK_EQUALS(TEXT("change request created"), FindCall(*Transport, TEXT("CreateChangeRequest")) != INDEX_NONE, true);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::ReviewOnly::A failed change request fails the submit", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeReviewOnlyScript();
	Script->LastValidated = NewRevision;
	TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
	FModelFixture Fixture(Script, TEXT("-validate -create-review"), nullptr, EnableReviewOnly(Transport));
	Transport->AnswerMethod(TEXT("CreateChangeRequest"), 400, TEXT("{\"code\":\"invalid_argument\",\"message\":\"no\"}"));
	REQUIRE(Fixture.WaitUntilReady());

	Fixture.Model->StartSubmitProcess(/*bSkipShelfDialog*/ true);
	CHECK_EQUALS(TEXT("settled"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("not finished"), FModelInterface::GetState() == ESubmitToolAppState::Finished, false);
	const TSharedPtr<IReviewService> Review = Fixture.Model->GetServiceProvider()->GetService<IReviewService>();
	REQUIRE(Review.IsValid());
	CHECK_EQUALS(TEXT("change request failed"), Review->GetLastOutcome().bAttempted && !Review->GetLastOutcome().bSucceeded, true);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::ReviewOnly::Change request creation off refuses before Submitting", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	TSharedRef<FBackendScript> Script = MakeReviewOnlyScript();
	Script->LastValidated = NewRevision;
	TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
	FModelFixture Fixture(Script, TEXT("-validate -no-create-review"), nullptr, EnableReviewOnly(Transport));
	REQUIRE(Fixture.WaitUntilReady());

	Fixture.Model->StartSubmitProcess(/*bSkipShelfDialog*/ true);
	CHECK_EQUALS(TEXT("settled"), Fixture.WaitUntilSubmitSettled(), true);
	CHECK_EQUALS(TEXT("never Submitting"), Fixture.States.Contains(ESubmitToolAppState::Submitting), false);
	CHECK_EQUALS(TEXT("refusal names -create-review"), Fixture.Model->GetLastLoreSubmitRefusal().Contains(TEXT("-create-review")), true);
	CHECK_EQUALS(TEXT("nothing checked"), Script->CommitCalls.load(), 0);
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::ReviewOnly::A commit records last-validated-revision only on the validated chain", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	struct FChainCase
	{
		const TCHAR* Name;
		const TCHAR* LastValidated;
		const TCHAR* BranchPoint;
		bool bRecordSucceeds;
		bool bRecords;
		// What the commit reports: the revision it sits on (empty: the head validated on) and whether its files match.
		const TCHAR* CommitParent = TEXT("");
		bool bCommitMatches = true;
		bool bAnchorReadFails = false;
	};
	for (const FChainCase& Case : {
		FChainCase{ TEXT("child of the last validated"), HeadRevision, BranchPointRevision, true, true },
		FChainCase{ TEXT("first since the branch point"), TEXT(""), HeadRevision, true, true },
		FChainCase{ TEXT("after an unvalidated revision"), OtherRevision, BranchPointRevision, true, false },
		FChainCase{ TEXT("no metadata"), TEXT(""), TEXT(""), true, false },
		FChainCase{ TEXT("record refused"), HeadRevision, BranchPointRevision, false, true },
		FChainCase{ TEXT("committed on another revision"), HeadRevision, BranchPointRevision, true, false, OtherRevision, true },
		FChainCase{ TEXT("committed other files"), HeadRevision, BranchPointRevision, true, false, TEXT(""), false },
		FChainCase{ TEXT("last-validated-revision unreadable"), OtherRevision, HeadRevision, true, false, TEXT(""), true, true } })
	{
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		Script->bCommitUpdatesStatus = true;
		Script->LastValidated = Case.LastValidated;
		Script->BranchPoint = Case.BranchPoint;
		Script->bRecordSucceeds = Case.bRecordSucceeds;
		Script->CommitParent = Case.CommitParent;
		Script->bCommitMatches = Case.bCommitMatches;
		Script->bAnchorReadFails = Case.bAnchorReadFails;
		const bool bRefusedAfterCommit = FCString::Strlen(Case.CommitParent) > 0 || !Case.bCommitMatches;
		FModelFixture Fixture(Script, TEXT("-validate -no-create-review"), nullptr, &EnableRecording);
		REQUIRE(Fixture.WaitUntilValidated());
		Fixture.Model->StartSubmitProcess(true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: settled"), Case.Name), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: finished"), Case.Name), FModelInterface::GetState() == ESubmitToolAppState::Finished, true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: recorded"), Case.Name), Script->RecordCalls.load(), Case.bRecords ? 1 : 0);
		const FLoreSubmitResult& Result = Fixture.GetLoreChangelist().GetLastSubmitResult();
		if (Case.bRecords)
		{
			FScopeLock Lock(&Script->Mutex);
			CHECK_EQUALS_SENSITIVE(*FString::Printf(TEXT("%s: the new revision"), Case.Name), Script->Recorded, FString(NewRevision));
		}
		CHECK_EQUALS(*FString::Printf(TEXT("%s: reported"), Case.Name), Result.RecordedValidatedRevision.IsEmpty(), !(Case.bRecords && Case.bRecordSucceeds));
		CHECK_EQUALS(*FString::Printf(TEXT("%s: refusal warned"), Case.Name), Result.Warnings.ContainsByPredicate([](const FString& InWarning) { return InWarning.Contains(TEXT("could not record")); }), !Case.bRecordSucceeds);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: not recorded after the commit"), Case.Name), Result.bRecordRefused, bRefusedAfterCommit);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: not recorded after the commit, warned"), Case.Name),
			Result.Warnings.ContainsByPredicate([](const FString& InWarning) { return InWarning.StartsWith(TEXT("not recorded as")); }), bRefusedAfterCommit);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: not as validated"), Case.Name), Result.bNotAsValidated, bRefusedAfterCommit);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: metadata read at submit"), Case.Name), Script->AnchorReads.load(), bRefusedAfterCommit ? 0 : 1);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: off the validated chain"), Case.Name), Result.bNotOnValidatedChain, !Case.bRecords && !bRefusedAfterCommit);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: off the validated chain, warned"), Case.Name),
			Result.Warnings.ContainsByPredicate([](const FString& InWarning) { return InWarning.Contains(TEXT("is left at")); }), !Case.bRecords && !bRefusedAfterCommit);
	}
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::ReviewOnly::-revision records the head it pushes and the GUI Push records nothing", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	{
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		Script->LocalHead = NewRevision;
		Script->LastValidated = HeadRevision;
		FModelFixture Fixture(Script, *FString::Printf(TEXT("-validate -no-create-review -revision=%s"), NewRevision), nullptr, &EnableRecording);
		REQUIRE(Fixture.WaitUntilValidated());
		Fixture.Model->StartSubmitProcess(true);
		CHECK_EQUALS(TEXT("-revision: settled"), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(TEXT("-revision: one record"), Script->RecordCalls.load(), 1);
		FScopeLock Lock(&Script->Mutex);
		CHECK_EQUALS_SENSITIVE(TEXT("-revision: the pushed head"), Script->Recorded, FString(NewRevision));
	}
	{
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		Script->LocalHead = NewRevision;
		Script->LastValidated = HeadRevision;
		Script->bPushSucceeds = false;
		FModelFixture Fixture(Script, *FString::Printf(TEXT("-validate -no-create-review -revision=%s"), NewRevision), nullptr, &EnableRecording);
		REQUIRE(Fixture.WaitUntilValidated());
		Fixture.Model->StartSubmitProcess(true);
		CHECK_EQUALS(TEXT("-revision failed push: settled"), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(TEXT("-revision failed push: nothing recorded"), Script->RecordCalls.load(), 0);
	}
	{
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		Script->LocalHead = NewRevision;
		Script->bHasPendingFile = false;
		Script->LastValidated = HeadRevision;
		FModelFixture Fixture(Script, TEXT("-test-mode -no-create-review"), nullptr, &EnableRecording);
		REQUIRE(Fixture.WaitUntilReady());
		REQUIRE(Fixture.Model->IsLorePushWithoutChanges());
		Fixture.Model->StartLorePush();
		CHECK_EQUALS(TEXT("GUI push: settled"), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(TEXT("GUI push: pushed"), Script->CommitCalls.load(), 1);
		CHECK_EQUALS(TEXT("GUI push: nothing recorded"), Script->RecordCalls.load(), 0);
	}
}

GROUP_TEST_CASE("LoreSubmitModel", "SubmitTool::Lore::Model::Attributes::A GUI Push with change request creation off only takes back the passed marker", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitModelTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitTool, ELogVerbosity::NoLogging);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSubmitToolDebug, ELogVerbosity::NoLogging);
	const FString ChangeRequestId = TEXT("01a1d307-8a52-71ea-aed6-000000000009");
	const FString RepositoryId = FString::ChrN(32, TEXT('9'));
	const FString OpenChangeRequest = FString::Printf(TEXT("{\"changeRequests\": [{\"id\": \"%s\", \"repositoryId\": \"%s\", \"sequence\": \"9\", \"title\": \"Open\", \"state\": \"CHANGE_REQUEST_STATE_OPEN\", ")
		TEXT("\"compare\": {\"branchId\": \"%s\", \"branchName\": \"user/feature-tests\", \"headRevisionId\": \"%s\"}, \"base\": {\"branchId\": \"%s\", \"branchName\": \"user/feature\", \"headRevisionId\": \"%s\"}, ")
		TEXT("\"authorUserId\": \"%s\", \"type\": \"CHANGE_REQUEST_TYPE_MERGE\", \"checks\": []}], \"totalSize\": 1}"),
		*ChangeRequestId, *RepositoryId, *FString::ChrN(32, TEXT('c')), HeadRevision, *FString::ChrN(32, TEXT('d')), BranchPointRevision, *FString::ChrN(32, TEXT('1')));
	for (const bool bHeadValidated : { false, true })
	{
		const TCHAR* Case = bHeadValidated ? TEXT("validated head") : TEXT("unvalidated head");
		TSharedRef<FBackendScript> Script = MakeShared<FBackendScript>();
		Script->LocalHead = NewRevision;
		Script->bHasPendingFile = false;
		Script->LastValidated = bHeadValidated ? NewRevision : HeadRevision;
		TSharedRef<FFakeLoreWebApiTransport> Transport = MakeShared<FFakeLoreWebApiTransport>();
		Transport->AnswerMethod(TEXT("ListChangeRequests"), 200, OpenChangeRequest);
		Transport->AnswerMethod(TEXT("SetAttributes"), 200, TEXT("{}"));
		Transport->AnswerMethod(TEXT("RemoveAttributes"), 200, TEXT("{}"));
		// Creation on at startup fetches the open change request; the user then turns creation off.
		FModelFixture Fixture(Script, TEXT("-test-mode -create-review"), nullptr, [Transport](FSubmitToolParameters& InParameters)
		{
			EnableRecording(InParameters);
			EnableTagAttributes(Transport)(InParameters);
			InParameters.LoreParameters.bWriteTagAttributesOnChangeRequest = true;
			FCrowdReviewService::SetTransportOverride(Transport, LoreTestFakes::FFakeLoreWebApiAccess::MakeResolver(LoreTestFakes::FFakeLoreWebApiAccess::Make(FString::ChrN(32, TEXT('1')),
				{ { TEXT("user/feature-tests"), FString::ChrN(32, TEXT('c')) }, { TEXT("user/feature"), FString::ChrN(32, TEXT('d')) } })));
		});
		REQUIRE(Fixture.WaitUntilReady());
		REQUIRE(LoreTestFakes::PumpUntil([&Fixture]() { return Fixture.Model->HasSwarmReview(); }));
		REQUIRE(Fixture.Model->IsLorePushWithoutChanges());
		Fixture.Model->SetLoreCreateReview(false);
		const int32 CallsBefore = Transport->Calls.Num();

		Fixture.Model->StartLorePush();
		CHECK_EQUALS(*FString::Printf(TEXT("%s: settled"), Case), Fixture.WaitUntilSubmitSettled(), true);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: pushed"), Case), Script->CommitCalls.load(), 1);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: nothing pending"), Case), LoreTestFakes::PumpUntil([&Fixture]() { return !Fixture.GetLoreChangelist().IsAttributePhaseInFlight(); }), true);
		TArray<FString> After;
		for (int32 Index = CallsBefore; Index < Transport->Calls.Num(); ++Index)
		{
			After.Add(Transport->Method(Index));
		}
		CHECK_EQUALS(*FString::Printf(TEXT("%s: no attribute set"), Case), After.Contains(TEXT("SetAttributes")), false);
		CHECK_EQUALS(*FString::Printf(TEXT("%s: marker removed"), Case), After.Contains(TEXT("RemoveAttributes")), !bHeadValidated);
		const int32 Remove = Transport->Methods().IndexOfByKey(FString(TEXT("RemoveAttributes")));
		if (!bHeadValidated && Remove != INDEX_NONE)
		{
			const TSharedPtr<FJsonObject>* Subject = nullptr;
			const TSharedPtr<FJsonObject>* ChangeRequest = nullptr;
			FString SentId;
			const bool bHasSubject = Transport->Calls[Remove].Json.IsValid() && Transport->Calls[Remove].Json->TryGetObjectField(TEXT("subject"), Subject)
				&& (*Subject)->TryGetObjectField(TEXT("changeRequest"), ChangeRequest) && (*ChangeRequest)->TryGetStringField(TEXT("changeRequestId"), SentId);
			CHECK_EQUALS(*FString::Printf(TEXT("%s: removed from the open change request"), Case), bHasSubject && SentId == ChangeRequestId, true);
		}
	}
}

#endif // WITH_LOW_LEVEL_TESTS
