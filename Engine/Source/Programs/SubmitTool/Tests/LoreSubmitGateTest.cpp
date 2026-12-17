// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Covers the Lore submit decisions that need no workspace: the submit gate (refresh/submit in flight,
// the remote state, a push of existing revisions, an empty commit message), the stage a finished commit and
// push ends in, the staged-outside-StatusPaths check, the -revision workspace match, the branch
// the change request compares, the headless exit code mapping, and the shelf comparison that refuses a dry run.

#if WITH_LOW_LEVEL_TESTS

#include "TestHarness.h"
#include "TestCommon/Expectations.h"

#include "LoreFakes.h"
#include "Lore/CrowdReviewService.h"
#include "Lore/HeadlessSubmitOutcome.h"
#include "Lore/LoreChangelistService.h"
#include "Models/ModelInterface.h"
#include "Models/SCFile.h"
#include "Parameters/SubmitToolParameters.h"

namespace LoreSubmitGateTestHelpers
{
	FLoreBranchSync MakeInSync()
	{
		FLoreBranchSync Sync;
		Sync.bRemoteAnswered = true;
		Sync.bRemoteBranchExists = true;
		Sync.LocalHeadRevision = TEXT("aaaa");
		Sync.RemoteHeadRevision = TEXT("aaaa");
		return Sync;
	}

	FLoreSubmitGate MakeReadyGate()
	{
		FLoreSubmitGate Gate;
		Gate.bStateKnown = true;
		Gate.NumFiles = 1;
		Gate.BranchName = TEXT("user/feature-tests");
		Gate.Description = TEXT("Title\n\nBody");
		Gate.Sync = MakeInSync();
		Gate.Official.bAttempted = true;
		Gate.Official.CurrentBranch = Gate.BranchName;
		return Gate;
	}

	FSCFileRef MakeFile(const TCHAR* InPath, ESCFileState InState = ESCFileState::Edit)
	{
		return MakeShared<FSCFile>(InPath, InPath, InState);
	}

	FString PushedId() { return FString::ChrN(32, TEXT('c')); }
	FString DevBaseId() { return FString::ChrN(32, TEXT('d')); }
	FString ParentId() { return FString::ChrN(32, TEXT('e')); }

	FLoreParameters MakeReviewParameters()
	{
		FLoreParameters Parameters;
		Parameters.WebApiUrl = TEXT("https://web-api.example.com/rpc/");
		Parameters.RepositoryId = FString::ChrN(32, TEXT('0'));
		return Parameters;
	}

	// Answers every list with no change request and every create with change request #7.
	struct FReviewFakes
	{
		FReviewFakes()
			: Transport(MakeShared<LoreTestFakes::FFakeLoreWebApiTransport>())
			, Access(LoreTestFakes::FFakeLoreWebApiAccess::Make(FString::ChrN(32, TEXT('1')), { { TEXT("pushed/branch"), PushedId() }, { TEXT("dev/base"), DevBaseId() }, { TEXT("parent/branch"), ParentId() } }))
		{
		}

		void QueueCreated()
		{
			Transport->Queue(200, TEXT("{}"));
			Transport->Queue(200, TEXT("{\"changeRequest\": {\"id\": \"01a1d307-8a52-71ea-aed6-000000000007\", \"sequence\": \"7\", \"state\": \"CHANGE_REQUEST_STATE_OPEN\"}}"));
		}

		TSharedRef<LoreTestFakes::FFakeLoreWebApiTransport> Transport;
		TSharedRef<LoreTestFakes::FFakeLoreWebApiAccess> Access;
	};
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::SubmitGate::Refusal reasons in order", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	const FLoreParameters Policy;

	CHECK(FLoreChangelistService::EvaluateSubmitRefusal(MakeReadyGate(), Policy).IsEmpty());

	// Each condition alone, in the order the gate checks them, with the text its reason contains.
	struct FCondition
	{
		const TCHAR* Reason;
		TFunction<void(FLoreSubmitGate&)> Apply;
	};
	const TArray<FCondition> Conditions = {
		{ TEXT("validate-only"), [](FLoreSubmitGate& Gate) { Gate.RequestedRevision = TEXT("abc"); } },
		{ TEXT("already in progress"), [](FLoreSubmitGate& Gate) { Gate.bSubmitInFlight = true; } },
		{ TEXT("being refreshed"), [](FLoreSubmitGate& Gate) { Gate.bStatusInFlight = true; } },
		{ TEXT("not known"), [](FLoreSubmitGate& Gate) { Gate.bStateKnown = false; } },
		{ TEXT("no pending files"), [](FLoreSubmitGate& Gate) { Gate.NumFiles = 0; } },
		{ TEXT("Sync first"), [](FLoreSubmitGate& Gate) { Gate.Sync.bRemoteAhead = true; Gate.Sync.RemoteHeadRevision = TEXT("cccc"); } },
		{ TEXT("description is empty"), [](FLoreSubmitGate& Gate) { Gate.Description = FString(); } },
	};

	for (int32 First = 0; First < Conditions.Num(); ++First)
	{
		FLoreSubmitGate Alone = MakeReadyGate();
		Conditions[First].Apply(Alone);
		const FString AloneReason = FLoreChangelistService::EvaluateSubmitRefusal(Alone, Policy);
		CHECK_MESSAGE(*FString::Printf(TEXT("%s alone gave '%s'"), Conditions[First].Reason, *AloneReason), AloneReason.Contains(Conditions[First].Reason));

		// With any later condition also present, the earlier reason is the one reported.
		for (int32 Second = First + 1; Second < Conditions.Num(); ++Second)
		{
			FLoreSubmitGate Both = MakeReadyGate();
			Conditions[First].Apply(Both);
			Conditions[Second].Apply(Both);
			const FString Reason = FLoreChangelistService::EvaluateSubmitRefusal(Both, Policy);
			CHECK_MESSAGE(*FString::Printf(TEXT("%s with %s gave '%s'"), Conditions[First].Reason, Conditions[Second].Reason, *Reason), Reason.Contains(Conditions[First].Reason));
		}
	}
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::SubmitGate::Unpushed local revisions go out with the commit and a remote ahead refuses", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	const FLoreParameters Policy;

	// The commit is never stranded behind earlier local revisions: the push publishes them with it.
	FLoreSubmitGate Gate = MakeReadyGate();
	Gate.Sync.bLocalAhead = true;
	Gate.Sync.LocalHeadRevision = TEXT("bbbb");
	CHECK_EQUALS(TEXT("local ahead"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy), FString());

	Gate = MakeReadyGate();
	Gate.Sync.LocalHeadRevision = TEXT("bbbb");
	CHECK_EQUALS(TEXT("heads differ"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy), FString());

	// The first push creates the branch on the remote.
	Gate = MakeReadyGate();
	Gate.Sync.bRemoteBranchExists = false;
	Gate.Sync.RemoteHeadRevision.Reset();
	CHECK_EQUALS(TEXT("branch not on the remote"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy), FString());

	// Remote only ahead (a stale workspace): refused before the commit, which the push would then strand.
	Gate = MakeReadyGate();
	Gate.Sync.RemoteHeadRevision = TEXT("cccc");
	Gate.Sync.bRemoteAhead = true;
	CHECK(FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).Contains(TEXT("Sync first")));

	// Both ahead (diverged): refused.
	Gate.Sync.bLocalAhead = true;
	CHECK_FALSE(FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).IsEmpty());
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::SubmitGate::A commit from an instance behind its branch's local head is refused", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	const FLoreParameters Policy;

	FLoreSubmitGate Gate = MakeReadyGate();
	Gate.Sync.CurrentRevision = Gate.Sync.LocalHeadRevision;
	CHECK_EQUALS(TEXT("at the local head"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy), FString());
	Gate.Sync.CurrentRevision = Gate.Sync.LocalHeadRevision.ToUpper();
	CHECK_EQUALS(TEXT("hash case ignored"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy), FString());

	// Another instance on the same store committed and pushed: local and remote heads agree, this instance is behind.
	Gate.Sync.CurrentRevision = TEXT("9999");
	const FString Reason = FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy);
	CHECK_MESSAGE(*Reason, Reason.Contains(TEXT("Sync first")) && Reason.Contains(TEXT("9999")) && Reason.Contains(TEXT("aaaa")));
	Gate.bPush = false;
	CHECK_EQUALS(TEXT("a local commit is refused too"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).Contains(TEXT("Sync first")), true);

	Gate.Sync.CurrentRevision.Reset();
	CHECK_EQUALS(TEXT("unknown instance revision"), FLoreChangelistService::EvaluateInstanceAtLocalHead(Gate.Sync), FString());
	Gate.Sync.CurrentRevision = TEXT("9999");
	Gate.Sync.LocalHeadRevision.Reset();
	CHECK_EQUALS(TEXT("unknown local head"), FLoreChangelistService::EvaluateInstanceAtLocalHead(Gate.Sync), FString());
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::SubmitGate::Unpushed revisions decision table", "[SubmitTool][Lore]")
{
	// One row per remote situation. Refused rows name the text of the reason.
	struct FRow
	{
		const TCHAR* Name;
		bool bRemoteAnswered;
		bool bRemoteBranchExists;
		bool bLocalAhead;
		bool bRemoteAhead;
		const TCHAR* LocalHead;
		const TCHAR* RemoteHead;
		const TCHAR* Refusal;
	};
	const FRow Rows[] = {
		{ TEXT("in sync"), true, true, false, false, TEXT("aaaa"), TEXT("aaaa"), nullptr },
		{ TEXT("in sync, hash case differs"), true, true, false, false, TEXT("AAAA"), TEXT("aaaa"), nullptr },
		{ TEXT("local ahead"), true, true, true, false, TEXT("bbbb"), TEXT("aaaa"), nullptr },
		{ TEXT("heads differ, no flag"), true, true, false, false, TEXT("bbbb"), TEXT("aaaa"), nullptr },
		{ TEXT("remote only ahead"), true, true, false, true, TEXT("aaaa"), TEXT("cccc"), TEXT("Sync first") },
		{ TEXT("diverged"), true, true, true, true, TEXT("bbbb"), TEXT("cccc"), TEXT("Sync first") },
		// Branch not on the remote yet: the first push creates it.
		{ TEXT("no remote branch"), true, false, false, false, TEXT("bbbb"), TEXT(""), nullptr },
		{ TEXT("no remote branch, head unknown"), true, false, false, false, TEXT(""), TEXT(""), nullptr },
		{ TEXT("no remote branch, local ahead"), true, false, true, false, TEXT("bbbb"), TEXT(""), nullptr },
		// No authoritative answer (offline, expired login): refused, nothing shows what a push would publish.
		{ TEXT("no answer"), false, false, false, false, TEXT("bbbb"), TEXT(""), TEXT("did not answer") },
		{ TEXT("no answer, local ahead"), false, false, true, false, TEXT("bbbb"), TEXT(""), TEXT("did not answer") },
		{ TEXT("no answer, remote ahead flag"), false, false, false, true, TEXT("aaaa"), TEXT(""), TEXT("Re-authenticate") },
	};

	for (const FRow& Row : Rows)
	{
		FLoreBranchSync Sync;
		Sync.bRemoteAnswered = Row.bRemoteAnswered;
		Sync.bRemoteBranchExists = Row.bRemoteBranchExists;
		Sync.bLocalAhead = Row.bLocalAhead;
		Sync.bRemoteAhead = Row.bRemoteAhead;
		Sync.LocalHeadRevision = Row.LocalHead;
		Sync.RemoteHeadRevision = Row.RemoteHead;
		const FString Reason = FLoreChangelistService::EvaluateUnpushedRevisions(Sync);
		if (Row.Refusal == nullptr)
		{
			CHECK_MESSAGE(*FString::Printf(TEXT("%s: expected allowed, got '%s'"), Row.Name, *Reason), Reason.IsEmpty());
		}
		else
		{
			CHECK_MESSAGE(*FString::Printf(TEXT("%s: expected '%s', got '%s'"), Row.Name, Row.Refusal, *Reason), Reason.Contains(Row.Refusal));
		}
	}
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::SubmitGate::Local revisions can be pushed with the commit and a local commit is not gated by the remote", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	const FLoreParameters Policy;

	FLoreSubmitGate Gate = MakeReadyGate();
	Gate.Sync.bLocalAhead = true;
	Gate.Sync.LocalHeadRevision = TEXT("bbbb");
	CHECK(FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).IsEmpty());

	// The remote moved too: the push would be refused, so the commit still is.
	Gate.Sync.bRemoteAhead = true;
	Gate.Sync.RemoteHeadRevision = TEXT("cccc");
	CHECK_FALSE(FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).IsEmpty());

	// A remote that did not answer still refuses a push.
	Gate = MakeReadyGate();
	Gate.Sync.bRemoteAnswered = false;
	CHECK(FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).Contains(TEXT("did not answer")));

	// A commit that stays local does not depend on the remote at all.
	Gate.bPush = false;
	CHECK(FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).IsEmpty());
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::SubmitGate::A push-only submit pushes the validated local head and nothing else", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	const FLoreParameters Policy;
	const auto MakePushOnlyGate = []()
	{
		FLoreSubmitGate Gate = MakeReadyGate();
		Gate.RequestedRevision = TEXT("bbbb");
		Gate.ValidatedRevision = TEXT("bbbb");
		Gate.bPushOnly = true;
		Gate.Description.Reset();
		Gate.Sync.LocalHeadRevision = TEXT("bbbb");
		Gate.Sync.bLocalAhead = true;
		return Gate;
	};

	CHECK_EQUALS(TEXT("validated head, remote behind"), FLoreChangelistService::EvaluateSubmitRefusal(MakePushOnlyGate(), Policy), FString());

	FLoreSubmitGate Gate = MakePushOnlyGate();
	Gate.ValidatedRevision = TEXT("BBBB");
	CHECK_EQUALS(TEXT("hash case ignored"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy), FString());

	Gate = MakePushOnlyGate();
	Gate.bPush = false;
	CHECK_EQUALS(TEXT("the Commit mode does not stop a push of an existing revision"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy), FString());

	// The GUI Push after a restart has an empty description; the change request would have no title.
	Gate = MakePushOnlyGate();
	Gate.bCreateReview = true;
	CHECK_MESSAGE(TEXT("change request without a title"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).Contains(TEXT("takes its title from the description")));
	Gate.Description = TEXT("  \n ");
	CHECK_MESSAGE(TEXT("blank description"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).Contains(TEXT("takes its title from the description")));
	Gate.Description = TEXT("Title\n\nBody");
	CHECK_EQUALS(TEXT("change request with a title"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy), FString());

	Gate = MakePushOnlyGate();
	Gate.ValidatedRevision = TEXT("abcd");
	CHECK_MESSAGE(TEXT("not the head"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).Contains(TEXT("is not the local head")));

	Gate = MakePushOnlyGate();
	Gate.Sync.LocalHeadRevision = TEXT("aaaa");
	Gate.Sync.bLocalAhead = false;
	Gate.ValidatedRevision = TEXT("aaaa");
	CHECK_MESSAGE(TEXT("already on the remote"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).Contains(TEXT("nothing to push")));

	Gate = MakePushOnlyGate();
	Gate.Sync.bRemoteAhead = true;
	Gate.Sync.RemoteHeadRevision = TEXT("cccc");
	CHECK_MESSAGE(TEXT("remote ahead"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).Contains(TEXT("Sync first")));

	Gate = MakePushOnlyGate();
	Gate.Sync.bRemoteAnswered = false;
	CHECK_MESSAGE(TEXT("no answer"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).Contains(TEXT("did not answer")));

	Gate = MakePushOnlyGate();
	Gate.Sync.bRemoteBranchExists = false;
	Gate.Sync.RemoteHeadRevision.Reset();
	CHECK_EQUALS(TEXT("first push of the branch"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy), FString());

	// The GUI Push: no revision was validated, the branch is pushed to its head.
	Gate = MakePushOnlyGate();
	Gate.RequestedRevision.Reset();
	Gate.ValidatedRevision.Reset();
	Gate.NumFiles = 0;
	CHECK_EQUALS(TEXT("GUI push"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy), FString());

	// -revision without push-only stays validate-only.
	Gate = MakePushOnlyGate();
	Gate.bPushOnly = false;
	CHECK_MESSAGE(TEXT("validate-only"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Policy).Contains(TEXT("validate-only")));
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::SubmitGate::No pending files names the -revision that pushes the local revisions", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	FLoreSubmitGate Gate = MakeReadyGate();
	Gate.NumFiles = 0;
	CHECK_EQUALS(TEXT("in sync"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, FLoreParameters()), FString(TEXT("there are no pending files to commit")));

	Gate.Sync.LocalHeadRevision = TEXT("bbbb");
	const FString Reason = FLoreChangelistService::EvaluateSubmitRefusal(Gate, FLoreParameters());
	CHECK_MESSAGE(*Reason, Reason.Contains(TEXT("-revision bbbb")));

	CHECK_EQUALS(TEXT("in sync: nothing to push"), FLoreChangelistService::HasLocalRevisionsToPush(MakeInSync()), false);
	FLoreBranchSync Sync = MakeInSync();
	Sync.bLocalAhead = true;
	CHECK_EQUALS(TEXT("ahead flag with equal heads is stale"), FLoreChangelistService::HasLocalRevisionsToPush(Sync), false);
	Sync.LocalHeadRevision = TEXT("bbbb");
	CHECK_EQUALS(TEXT("heads differ"), FLoreChangelistService::HasLocalRevisionsToPush(Sync), true);
	Sync.bRemoteAhead = true;
	CHECK_EQUALS(TEXT("remote ahead"), FLoreChangelistService::HasLocalRevisionsToPush(Sync), false);
	Sync = MakeInSync();
	Sync.bRemoteBranchExists = false;
	Sync.RemoteHeadRevision.Reset();
	CHECK_EQUALS(TEXT("branch not on the remote"), FLoreChangelistService::HasLocalRevisionsToPush(Sync), true);
	Sync.bRemoteAnswered = false;
	CHECK_EQUALS(TEXT("no answer"), FLoreChangelistService::HasLocalRevisionsToPush(Sync), false);
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::SubmitGate::An empty commit message is refused", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	CHECK(FLoreChangelistService::EvaluateCommitMessage(TEXT("Title")).IsEmpty());
	CHECK(FLoreChangelistService::EvaluateCommitMessage(TEXT("Title\n\n#rb none")).IsEmpty());
	CHECK(FLoreChangelistService::EvaluateCommitMessage(TEXT("")).Contains(TEXT("description is empty")));
	CHECK_FALSE(FLoreChangelistService::EvaluateCommitMessage(TEXT(" \t ")).IsEmpty());
	CHECK_FALSE(FLoreChangelistService::EvaluateCommitMessage(TEXT("\nBody without a title")).IsEmpty());
	CHECK_FALSE(FLoreChangelistService::EvaluateCommitMessage(TEXT("   \n#rb none")).IsEmpty());

	// The submit gate refuses it before anything is committed or pushed.
	FLoreSubmitGate Gate = MakeReadyGate();
	Gate.Description = TEXT("  ");
	CHECK(FLoreChangelistService::EvaluateSubmitRefusal(Gate, FLoreParameters()).Contains(TEXT("description is empty")));
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::SubmitGate::Commit and push outcome", "[SubmitTool][Lore]")
{
	FLoreSubmitResult Result;
	CHECK(FLoreChangelistService::ClassifySubmitResult(Result) == ELoreSubmitStage::NothingCommitted);
	CHECK(FLoreChangelistService::GetUnpushedCommittedRevision(Result).IsEmpty());

	// Push failed: the commit is kept and reported as unpushed.
	Result.bCommitted = true;
	Result.Revision = TEXT("1234abcd");
	CHECK(FLoreChangelistService::ClassifySubmitResult(Result) == ELoreSubmitStage::CommittedNotPushed);
	CHECK_EQUALS_SENSITIVE(TEXT("unpushed revision"), FLoreChangelistService::GetUnpushedCommittedRevision(Result), FString(TEXT("1234abcd")));

	// Pushed: no committed_revision is reported.
	Result.bPushed = true;
	CHECK(FLoreChangelistService::ClassifySubmitResult(Result) == ELoreSubmitStage::Pushed);
	CHECK(FLoreChangelistService::GetUnpushedCommittedRevision(Result).IsEmpty());
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::SubmitGate::Files staged outside the validated set are found", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	const TArray<FSCFileRef> Validated = { MakeFile(TEXT("/ws/Engine/Source/A.cpp")), MakeFile(TEXT("/ws/Engine/Source/B.h"), ESCFileState::Add) };

	CHECK(FLoreChangelistService::FindFilesOutsideValidatedSet(Validated, Validated).IsEmpty());
	CHECK(FLoreChangelistService::FindFilesOutsideValidatedSet(Validated, { MakeFile(TEXT("/ws/Engine/Source/A.cpp")) }).IsEmpty());

	const TArray<FString> Outside = FLoreChangelistService::FindFilesOutsideValidatedSet(Validated,
		{ MakeFile(TEXT("/ws/Engine/Source/A.cpp")), MakeFile(TEXT("/ws/OtherProject/X.uasset"), ESCFileState::Add) });
	REQUIRE(Outside.Num() == 1);
	CHECK_EQUALS_SENSITIVE(TEXT("outside file"), Outside[0], FString(TEXT("/ws/OtherProject/X.uasset")));
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::Changelist::-revision must be what the workspace holds", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	const TArray<FSCFileRef> RevisionFiles = { MakeFile(TEXT("/ws/sandbox/a.txt")) };

	CHECK(FLoreChangelistService::EvaluateRevisionWorkspaceMatch(TEXT("abcd"), TEXT("ABCD"), RevisionFiles, {}).IsEmpty());
	// Local changes to files the revision does not touch do not matter.
	CHECK(FLoreChangelistService::EvaluateRevisionWorkspaceMatch(TEXT("abcd"), TEXT("abcd"), RevisionFiles, { MakeFile(TEXT("/ws/sandbox/b.txt")) }).IsEmpty());

	FString Reason = FLoreChangelistService::EvaluateRevisionWorkspaceMatch(TEXT("abcd"), TEXT("ef01"), RevisionFiles, {});
	CHECK(Reason.Contains(TEXT("the workspace is at revision ef01")));
	Reason = FLoreChangelistService::EvaluateRevisionWorkspaceMatch(TEXT("abcd"), FString(), RevisionFiles, {});
	CHECK_FALSE(Reason.IsEmpty());
	Reason = FLoreChangelistService::EvaluateRevisionWorkspaceMatch(TEXT("abcd"), TEXT("abcd"), RevisionFiles, { MakeFile(TEXT("/ws/sandbox/a.txt")) });
	CHECK(Reason.Contains(TEXT("have local changes")));
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::Changelist::-revision check scans exactly the revision's paths", "[SubmitTool][Lore]")
{
	// A workspace configured not to scan, and narrowed to other paths: the revision check scans anyway,
	// and only the revision's own files.
	FLoreParameters Configured;
	Configured.bScanWorkingTree = false;
	Configured.StatusPaths = { TEXT("Engine/Other") };
	Configured.DepotPathPrefix = TEXT("//Depot/Main/");
	const TArray<FString> RevisionPaths = { TEXT("Engine/Sandbox/a.txt"), TEXT("Engine/Sandbox/deleted.txt") };

	const FLoreParameters Scanned = FLoreChangelistService::MakeScannedPathsParameters(Configured, RevisionPaths);
	CHECK_EQUALS(TEXT("scan forced on"), Scanned.bScanWorkingTree, true);
	CHECK_EQUALS(TEXT("paths are the revision's"), Scanned.StatusPaths == RevisionPaths, true);
	CHECK_EQUALS_SENSITIVE(TEXT("other keys kept"), Scanned.DepotPathPrefix, FString(TEXT("//Depot/Main/")));
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::CrowdReview::The change request compares the pushed branch", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	FLoreParameters Parameters = MakeReviewParameters();
	Parameters.ReviewBaseBranch = TEXT("dev/base");
	FReviewFakes Fakes;
	Fakes.QueueCreated();
	// No service provider: the startup branch is unknown, only the branch passed in can be used.
	TSharedRef<IReviewService> Service = MakeShared<FCrowdReviewService>(Parameters, nullptr, Fakes.Transport, LoreTestFakes::FFakeLoreWebApiAccess::MakeResolver(Fakes.Access));

	bool bCalled = false;
	bool bSucceeded = false;
	Service->CreateReviewForBranch(TEXT("pushed/branch"), TEXT("Title\n\nBody"), false, {}, OnCreateReviewComplete::CreateLambda([&bCalled, &bSucceeded](bool bInSuccess, const FString&)
	{
		bCalled = true;
		bSucceeded = bInSuccess;
	}));

	CHECK_EQUALS(TEXT("completed"), bCalled, true);
	CHECK_EQUALS(TEXT("succeeded"), bSucceeded, true);
	REQUIRE(Fakes.Transport->Calls.Num() == 2);
	CHECK_EQUALS_SENSITIVE(TEXT("create compares the pushed branch"), Fakes.Transport->StringField(1, TEXT("compareBranchId")), PushedId());
	CHECK_EQUALS_SENSITIVE(TEXT("base from config"), Fakes.Transport->StringField(1, TEXT("baseBranchId")), DevBaseId());
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::CrowdReview::An empty ReviewBaseBranch targets the parent branch", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	FLoreParameters Parameters = MakeReviewParameters();
	FReviewFakes Fakes;
	Fakes.QueueCreated();
	TSharedRef<FCrowdReviewService> Service = MakeShared<FCrowdReviewService>(Parameters, nullptr, Fakes.Transport, LoreTestFakes::FFakeLoreWebApiAccess::MakeResolver(Fakes.Access));
	FString Parent = TEXT("parent/branch");
	Service->SetParentBranchSource([&Parent]() { return Parent; });
	CHECK_EQUALS_SENSITIVE(TEXT("default base"), Service->GetBaseBranch(), FString(TEXT("parent/branch")));

	bool bSucceeded = false;
	Service->CreateReviewForBranch(TEXT("pushed/branch"), TEXT("Title\n\nBody"), false, {}, OnCreateReviewComplete::CreateLambda([&bSucceeded](bool bInSuccess, const FString&)
	{
		bSucceeded = bInSuccess;
	}));
	CHECK_EQUALS(TEXT("succeeded"), bSucceeded, true);
	CHECK_EQUALS_SENSITIVE(TEXT("base is the parent branch"), Fakes.Transport->StringField(1, TEXT("baseBranchId")), ParentId());

	Parameters.ReviewBaseBranch = TEXT("dev/base");
	CHECK_EQUALS_SENSITIVE(TEXT("explicit base wins"), Service->GetBaseBranch(), FString(TEXT("dev/base")));

	Parameters.ReviewBaseBranch.Reset();
	Parent.Reset();
	const int32 CallsBefore = Fakes.Transport->Calls.Num();
	bool bCalled = false;
	Service->CreateReviewForBranch(TEXT("pushed/branch"), TEXT("Title"), false, {}, OnCreateReviewComplete::CreateLambda([&bCalled, &bSucceeded](bool bInSuccess, const FString&)
	{
		bCalled = true;
		bSucceeded = bInSuccess;
	}));
	CHECK_EQUALS(TEXT("unresolved: completed"), bCalled, true);
	CHECK_EQUALS(TEXT("unresolved: fails"), bSucceeded, false);
	CHECK(Service->GetLastOutcome().ErrorMessage.Contains(TEXT("ReviewBaseBranch")));
	CHECK(Service->GetLastOutcome().ErrorMessage.Contains(TEXT("parent")));
	CHECK_EQUALS(TEXT("unresolved: no request"), Fakes.Transport->Calls.Num(), CallsBefore);
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Headless::Submit outcome maps to exit code and verdict", "[SubmitTool][Lore]")
{
	FHeadlessSubmitObservation Observation;
	Observation.bEnteredSubmitting = true;
	Observation.bSubmitDone = true;
	Observation.bSubmitSuccess = true;
	FHeadlessSubmitOutcome Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK(Outcome.ExitCode == EValidateExitCode::Passed);
	CHECK_EQUALS_SENSITIVE(TEXT("submitted"), FString(Outcome.Verdict), FString(TEXT("SUBMITTED")));

	Observation.bReviewAttempted = true;
	Observation.bReviewSucceeded = false;
	Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK(Outcome.ExitCode == EValidateExitCode::ReviewFailed);
	CHECK_EQUALS(TEXT("exit 8"), static_cast<int32>(Outcome.ExitCode), 8);
	CHECK_EQUALS_SENSITIVE(TEXT("review failed"), FString(Outcome.Verdict), FString(TEXT("SUBMITTED_REVIEW_FAILED")));

	Observation.bReviewSucceeded = true;
	CHECK(FHeadlessSubmitOutcomeMapper::Map(Observation).ExitCode == EValidateExitCode::Passed);

	// Push failed (submit done, not successful).
	Observation = FHeadlessSubmitObservation();
	Observation.bEnteredSubmitting = true;
	Observation.bSubmitDone = true;
	Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK(Outcome.ExitCode == EValidateExitCode::SubmitFailed);
	CHECK_EQUALS_SENSITIVE(TEXT("submit failed"), FString(Outcome.Verdict), FString(TEXT("SUBMIT_FAILED")));

	// The wait ended without an answer.
	Observation.bSubmitDone = false;
	Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK_EQUALS_SENSITIVE(TEXT("timeout"), FString(Outcome.Verdict), FString(TEXT("SUBMIT_TIMEOUT")));

	// Aborted while the Lore worker still commits or pushes: reported as a timeout, not a failure.
	Observation.bSubmitAborted = true;
	CHECK_EQUALS_SENSITIVE(TEXT("aborted"), FString(FHeadlessSubmitOutcomeMapper::Map(Observation).Verdict), FString(TEXT("SUBMIT_FAILED")));
	Observation.bLoreSubmitInFlight = true;
	CHECK_EQUALS_SENSITIVE(TEXT("in flight"), FString(FHeadlessSubmitOutcomeMapper::Map(Observation).Verdict), FString(TEXT("SUBMIT_TIMEOUT")));

	// Declined before Submitting.
	Observation = FHeadlessSubmitObservation();
	Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK(Outcome.ExitCode == EValidateExitCode::NotSubmitted);
	CHECK_EQUALS_SENSITIVE(TEXT("not submitted"), FString(Outcome.Verdict), FString(TEXT("NOT_SUBMITTED")));
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Headless::A dry-run submit is DRY_RUN, exit 10", "[SubmitTool][Lore]")
{
	FHeadlessSubmitObservation Observation;
	Observation.bEnteredSubmitting = true;
	Observation.bSubmitDone = true;
	Observation.bDryRun = true;
	FHeadlessSubmitOutcome Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK_EQUALS_SENSITIVE(TEXT("dry run"), FString(Outcome.Verdict), FString(TEXT("DRY_RUN")));
	CHECK_EQUALS(TEXT("dry run: exit 10"), static_cast<int32>(Outcome.ExitCode), 10);
	CHECK_EQUALS_SENSITIVE(TEXT("dry run: no failure reason"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString());
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Headless::A dry run whose shelf is not restored is SUBMIT_FAILED, exit 5", "[SubmitTool][Lore]")
{
	FHeadlessSubmitObservation Observation;
	Observation.bEnteredSubmitting = true;
	Observation.bSubmitDone = true;
	Observation.bDryRun = true;
	Observation.bShelfNotRestored = true;
	const FHeadlessSubmitOutcome Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK_EQUALS_SENSITIVE(TEXT("shelf not restored: submit failed"), FString(Outcome.Verdict), FString(TEXT("SUBMIT_FAILED")));
	CHECK_EQUALS(TEXT("shelf not restored: exit 5"), static_cast<int32>(Outcome.ExitCode), 5);
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Headless::A shelf differs from the local files by depot path or action", "[SubmitTool][Lore]")
{
	const auto MakeFile = [](const TCHAR* InDepotPath, ESCFileState InState) { return FSCFileRef(MakeShared<FSCFile>(FString(), InDepotPath, InState)); };
	const TArray<FSCFileRef> Local = { MakeFile(TEXT("//Depot/A.cpp"), ESCFileState::Edit), MakeFile(TEXT("//Depot/B.cpp"), ESCFileState::Add) };

	CHECK_EQUALS(TEXT("same files and actions: no difference"), FModelInterface::DoesShelfFileListDiffer({ MakeFile(TEXT("//depot/a.cpp"), ESCFileState::Edit), MakeFile(TEXT("//Depot/B.cpp"), ESCFileState::Add) }, Local), false);
	CHECK_EQUALS(TEXT("a file only the shelf holds"), FModelInterface::DoesShelfFileListDiffer({ MakeFile(TEXT("//Depot/A.cpp"), ESCFileState::Edit), MakeFile(TEXT("//Depot/B.cpp"), ESCFileState::Add), MakeFile(TEXT("//Depot/C.cpp"), ESCFileState::Edit) }, Local), true);
	CHECK_EQUALS(TEXT("a file only the CL holds"), FModelInterface::DoesShelfFileListDiffer({ MakeFile(TEXT("//Depot/A.cpp"), ESCFileState::Edit) }, Local), true);
	CHECK_EQUALS(TEXT("another action on the same file"), FModelInterface::DoesShelfFileListDiffer({ MakeFile(TEXT("//Depot/A.cpp"), ESCFileState::Delete), MakeFile(TEXT("//Depot/B.cpp"), ESCFileState::Add) }, Local), true);
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Headless::A Lore submit is SUBMITTED only when pushed", "[SubmitTool][Lore]")
{
	// A successful submit callback without a push: the commit stayed local.
	FHeadlessSubmitObservation Observation;
	Observation.bLoreMode = true;
	Observation.bEnteredSubmitting = true;
	Observation.bSubmitDone = true;
	Observation.bSubmitSuccess = true;
	FHeadlessSubmitOutcome Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK_EQUALS_SENSITIVE(TEXT("not pushed: not submitted"), FString(Outcome.Verdict), FString(TEXT("SUBMIT_FAILED")));
	CHECK_EQUALS(TEXT("not pushed: exit 5"), static_cast<int32>(Outcome.ExitCode), 5);

	// -commit-only asked for exactly that.
	Observation.bLoreCommitOnly = true;
	Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK_EQUALS_SENSITIVE(TEXT("commit-only"), FString(Outcome.Verdict), FString(TEXT("COMMITTED")));
	CHECK_EQUALS(TEXT("commit-only: exit 0"), static_cast<int32>(Outcome.ExitCode), 0);
	CHECK_EQUALS_SENSITIVE(TEXT("commit-only: no failure"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString());

	// A failed -commit-only commit is still a failure.
	Observation.bSubmitSuccess = false;
	Observation.LoreFailure = ELoreSubmitFailure::Commit;
	CHECK_EQUALS_SENSITIVE(TEXT("commit-only failed"), FString(FHeadlessSubmitOutcomeMapper::Map(Observation).Verdict), FString(TEXT("SUBMIT_FAILED")));
	CHECK_EQUALS_SENSITIVE(TEXT("commit failed"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString(TEXT("commit_failed")));

	// The push makes the submit.
	Observation = FHeadlessSubmitObservation();
	Observation.bLoreMode = true;
	Observation.bEnteredSubmitting = true;
	Observation.bSubmitDone = true;
	Observation.bSubmitSuccess = true;
	Observation.bLorePushed = true;
	CHECK_EQUALS_SENSITIVE(TEXT("pushed"), FString(FHeadlessSubmitOutcomeMapper::Map(Observation).Verdict), FString(TEXT("SUBMITTED")));
	CHECK_EQUALS_SENSITIVE(TEXT("pushed: no failure"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString());

	// Failure reasons of a submit that started.
	Observation = FHeadlessSubmitObservation();
	Observation.bLoreMode = true;
	Observation.bEnteredSubmitting = true;
	Observation.bSubmitDone = true;
	Observation.LoreFailure = ELoreSubmitFailure::Push;
	CHECK_EQUALS_SENSITIVE(TEXT("push failed"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString(TEXT("push_failed")));
	Observation.LoreFailure = ELoreSubmitFailure::PreCommitCheck;
	CHECK_EQUALS_SENSITIVE(TEXT("pre-commit check"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString(TEXT("precommit_check_failed")));
	Observation.LoreFailure = ELoreSubmitFailure::None;
	CHECK_EQUALS_SENSITIVE(TEXT("no Lore step"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString(TEXT("aborted")));
	Observation.bPresubmitFailed = true;
	CHECK_EQUALS_SENSITIVE(TEXT("presubmit"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString(TEXT("presubmit_failed")));
	Observation.bLoreSubmitInFlight = true;
	CHECK_EQUALS_SENSITIVE(TEXT("in flight"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString(TEXT("submit_timeout")));

	// Perforce keeps its mapping: the submit callback alone is the submit.
	Observation = FHeadlessSubmitObservation();
	Observation.bEnteredSubmitting = true;
	Observation.bSubmitDone = true;
	Observation.bSubmitSuccess = true;
	CHECK_EQUALS_SENSITIVE(TEXT("perforce submitted"), FString(FHeadlessSubmitOutcomeMapper::Map(Observation).Verdict), FString(TEXT("SUBMITTED")));
	Observation.bLoreCommitOnly = true;
	CHECK_EQUALS_SENSITIVE(TEXT("perforce ignores the Lore fields"), FString(FHeadlessSubmitOutcomeMapper::Map(Observation).Verdict), FString(TEXT("SUBMITTED")));

	CHECK_EQUALS_SENSITIVE(TEXT("no failure name"), FString(FLoreChangelistService::GetFailureName(ELoreSubmitFailure::None)), FString());
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Headless::A change request only submit is REVIEW_UPDATED", "[SubmitTool][Lore]")
{
	FHeadlessSubmitObservation Observation;
	Observation.bLoreMode = true;
	Observation.bLoreReviewOnly = true;
	Observation.bEnteredSubmitting = true;
	Observation.bSubmitDone = true;
	Observation.bSubmitSuccess = true;
	FHeadlessSubmitOutcome Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK_EQUALS_SENSITIVE(TEXT("updated"), FString(Outcome.Verdict), FString(TEXT("REVIEW_UPDATED")));
	CHECK_EQUALS(TEXT("updated: exit 0"), static_cast<int32>(Outcome.ExitCode), 0);
	CHECK_EQUALS_SENSITIVE(TEXT("updated: no failure"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString());

	// Whatever the commit mode says: a change request only submit commits nothing.
	Observation.bLoreCommitOnly = true;
	CHECK_EQUALS_SENSITIVE(TEXT("not COMMITTED"), FString(FHeadlessSubmitOutcomeMapper::Map(Observation).Verdict), FString(TEXT("REVIEW_UPDATED")));

	Observation.bSubmitSuccess = false;
	Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
	CHECK_EQUALS_SENSITIVE(TEXT("failed"), FString(Outcome.Verdict), FString(TEXT("SUBMIT_FAILED")));
	CHECK_EQUALS_SENSITIVE(TEXT("failed: the change request"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString(TEXT("review_failed")));
	Observation.LoreFailure = ELoreSubmitFailure::PreCommitCheck;
	CHECK_EQUALS_SENSITIVE(TEXT("failed: the head check"), FString(FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation)), FString(TEXT("precommit_check_failed")));
}

GROUP_TEST_CASE("LoreSubmitGate", "SubmitTool::Lore::SubmitGate::A change request only submit needs creation on, a depot root and a description", "[SubmitTool][Lore]")
{
	using namespace LoreSubmitGateTestHelpers;
	FLoreSubmitGate Gate = MakeReadyGate();
	Gate.NumFiles = 0;
	Gate.bReviewOnly = true;
	Gate.bCreateReview = true;
	CHECK_EQUALS(TEXT("allowed without files"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, FLoreParameters()), FString());

	Gate.bCreateReview = false;
	const FString Off = FLoreChangelistService::EvaluateSubmitRefusal(Gate, FLoreParameters());
	CHECK_MESSAGE(*Off, Off.Contains(TEXT("nothing to commit or push")) && Off.Contains(TEXT("-create-review")));

	Gate.bCreateReview = true;
	FLoreParameters RequireRoot;
	RequireRoot.bRequireOfficialDepotRoot = true;
	const FString NoRoot = FLoreChangelistService::EvaluateSubmitRefusal(Gate, RequireRoot);
	CHECK_MESSAGE(*NoRoot, NoRoot.Contains(TEXT("no depot root")));

	Gate.Description = TEXT(" \n ");
	const FString NoDescription = FLoreChangelistService::EvaluateSubmitRefusal(Gate, FLoreParameters());
	CHECK_MESSAGE(*NoDescription, NoDescription.Contains(TEXT("description, which is empty")));

	// The earlier refusals still come first.
	Gate.Description = TEXT("Title");
	Gate.bSubmitInFlight = true;
	CHECK(FLoreChangelistService::EvaluateSubmitRefusal(Gate, FLoreParameters()).Contains(TEXT("already in progress")));
}

#endif // WITH_LOW_LEVEL_TESTS
