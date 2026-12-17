// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Covers the Lore commit safety rules and their config: no branch is refused by name or metadata
// (branch protection is the server's), the absence of branch gating keys, the official branch walk
// past an unreadable branch and the nearest-wins rule, the depot root requirement, the
// committed-revision check before the push, unmarked edits next to the validated files, and the
// shipped Lore config (no branch gating keys, no Perforce-only arguments, the deployed layer complete).

#if WITH_LOW_LEVEL_TESTS

#include "TestHarness.h"
#include "TestCommon/Expectations.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Lore/LoreChangelistService.h"
#include "Lore/LoreOfficialBranch.h"
#include "Lore/LoreWorkspace.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/StringOutputDevice.h"
#include "Models/SCFile.h"
#include "Parameters/SubmitToolParameters.h"
#include "SubmitToolCoreUtils.h"
#include "UObject/Class.h"

namespace LoreSafetyPolicyTestHelpers
{
	FLoreOfficialBranch MakeReadBranch(const TCHAR* InBranch, const TCHAR* InP4Stream = TEXT(""), const TCHAR* InP4DepotPath = TEXT(""))
	{
		FLoreOfficialBranch Official;
		Official.bAttempted = true;
		Official.CurrentBranch = InBranch;
		Official.CurrentP4Stream = InP4Stream;
		Official.CurrentP4DepotPath = InP4DepotPath;
		return Official;
	}

	FSCFileRef MakeFile(const FString& InPath, ESCFileState InState = ESCFileState::Edit, const FString& InMovedFrom = FString())
	{
		return MakeShared<FSCFile>(InPath, InPath, InState, FString(), InMovedFrom);
	}

	FLoreCommittedEntry MakeEntry(const FString& InPath, ESCFileState InState = ESCFileState::Edit, bool bInIsFile = true, const FString& InMovedFrom = FString())
	{
		FLoreCommittedEntry Entry;
		Entry.Path = InPath;
		Entry.State = InState;
		Entry.bIsFile = bInIsFile;
		Entry.MovedFrom = InMovedFrom;
		return Entry;
	}

	struct FGraph
	{
		TMap<FString, FLoreBranchNode> Nodes;
		FString Current;
		TSet<FString> Failing;

		FGraph& Add(const FString& InName, const FString& InParent, const FString& InStream = FString(), const TArray<FString>& InStack = {})
		{
			FLoreBranchNode Node;
			Node.Id = InName;
			Node.Name = InName;
			Node.ParentId = InParent;
			Node.P4Stream = InStream;
			Node.StackIds = InStack;
			Nodes.Add(InName, Node);
			if (Current.IsEmpty())
			{
				Current = InName;
			}
			return *this;
		}

		FLoreOfficialBranch Resolve(const FLoreParameters& InParameters)
		{
			return FLoreOfficialBranchResolver::Resolve(FString(), [this](const FString& InKey, FLoreBranchNode& OutNode, FString& OutError)
			{
				const FString Key = InKey.IsEmpty() ? Current : InKey;
				const FLoreBranchNode* Node = Nodes.Find(Key);
				if (Node == nullptr || Failing.Contains(Key))
				{
					OutError = TEXT("permission denied");
					return false;
				}
				OutNode = *Node;
				return true;
			}, InParameters);
		}
	};

	// The official branch rules as an internal deployment configures them, with example depot names.
	FLoreParameters MakeMirrorParameters()
	{
		FLoreParameters Parameters;
		Parameters.OfficialBranchPatterns = { TEXT("main"), TEXT("Release-*"), TEXT("Dev-*") };
		FLoreDepotRootMapping Main;
		Main.Pattern = TEXT("main");
		Main.DepotRoot = TEXT("//Depot/Main/");
		FLoreDepotRootMapping Release;
		Release.Pattern = TEXT("Release-*");
		Release.DepotRoot = TEXT("//Depot/{Branch}/");
		Parameters.OfficialBranchDepotRoots = { Main, Release };
		return Parameters;
	}

	struct FScratchRoot
	{
		FScratchRoot()
			: Path(FPaths::Combine(FPlatformProcess::UserTempDir(), TEXT("SubmitToolLoreSafetyTest"), FGuid::NewGuid().ToString()))
		{
			FPaths::NormalizeDirectoryName(Path);
			IFileManager::Get().MakeDirectory(*Path, true);
		}

		~FScratchRoot()
		{
			IFileManager::Get().DeleteDirectory(*Path, false, true);
		}

		FString Path;
	};

	// Layer values per section and key, later layers replacing earlier ones key by key, which is how
	// the validator and presubmit sections are overridden (single keys, bIsDisabled).
	using FMergedConfig = TMap<FString, TMap<FString, TArray<FString>>>;

	bool MergeLayer(const FString& InPath, FMergedConfig& InOutMerged)
	{
		if (!IFileManager::Get().FileExists(*InPath))
		{
			return false;
		}
		FConfigFile File;
		File.Read(InPath);
		TArray<FString> SectionNames;
		File.GetKeys(SectionNames);
		for (const FString& SectionName : SectionNames)
		{
			const FConfigSection* Section = File.FindSection(SectionName);
			if (Section == nullptr)
			{
				continue;
			}
			TMap<FString, TArray<FString>> LayerKeys;
			for (const TPair<FName, FConfigValue>& Pair : *Section)
			{
				FString Key = Pair.Key.ToString();
				while (!Key.IsEmpty() && FCString::Strchr(TEXT("+-!.@*"), Key[0]) != nullptr)
				{
					Key.RightChopInline(1);
				}
				LayerKeys.FindOrAdd(Key).Add(Pair.Value.GetValue());
			}
			TMap<FString, TArray<FString>>& Merged = InOutMerged.FindOrAdd(SectionName);
			for (TPair<FString, TArray<FString>>& Pair : LayerKeys)
			{
				Merged.Add(Pair.Key, MoveTemp(Pair.Value));
			}
		}
		return true;
	}

	FString GetEngineDir()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::EngineDir());
	}

	// The SubmitTool config layers of a Lore session in load order, without the user and -ini-file
	// layers: base and NotForLicensees program config, project config folders next to Engine, then the
	// public and NotForLicensees Lore layers.
	TArray<FString> GetShippedLorePaths(const FString& InPlatform)
	{
		const FString Engine = GetEngineDir();
		const FString Root = FPaths::ConvertRelativePathToFull(FPaths::Combine(Engine, TEXT("..")));
		const auto Pair = [&InPlatform](const FString& InConfigDir, TArray<FString>& OutPaths)
		{
			OutPaths.Add(FPaths::Combine(InConfigDir, TEXT("SubmitTool.ini")));
			OutPaths.Add(FPaths::Combine(InConfigDir, InPlatform, InPlatform + TEXT("SubmitTool.ini")));
		};

		TArray<FString> Paths;
		Pair(FPaths::Combine(Engine, TEXT("Programs/SubmitTool/Config")), Paths);
		Pair(FPaths::Combine(Engine, TEXT("Restricted/NotForLicensees/Programs/SubmitTool/Config")), Paths);
		Pair(FPaths::Combine(Root, TEXT("Config")), Paths);
		Pair(FPaths::Combine(Engine, TEXT("Restricted/NotForLicensees/Config")), Paths);
		// The same folder rule as the parameters builder uses for project layers.
		TArray<FString> ProjectDirs;
		IFileManager::Get().FindFiles(ProjectDirs, *FPaths::Combine(Root, TEXT("*")), false, true);
		ProjectDirs.Sort();
		for (const FString& Dir : ProjectDirs)
		{
			if (!Dir.StartsWith(TEXT(".")) && Dir != TEXT("SubmitTool") && !Dir.Contains(TEXT("Engine"), ESearchCase::IgnoreCase))
			{
				Pair(FPaths::Combine(Root, Dir, TEXT("Config")), Paths);
			}
		}
		Pair(FPaths::Combine(Engine, TEXT("Programs/SubmitTool/Config/Lore")), Paths);
		Pair(FPaths::Combine(Engine, TEXT("Restricted/NotForLicensees/Programs/SubmitTool/Config/Lore")), Paths);
		return Paths;
	}

	// Lore layers only, the ones a deployment ships for Lore workspaces.
	TArray<FString> GetLoreLayerPaths()
	{
		const FString Engine = GetEngineDir();
		TArray<FString> Paths;
		for (const TCHAR* Dir : { TEXT("Programs/SubmitTool/Config/Lore"), TEXT("Restricted/NotForLicensees/Programs/SubmitTool/Config/Lore") })
		{
			Paths.Add(FPaths::Combine(Engine, Dir, TEXT("SubmitTool.ini")));
			for (const TCHAR* Platform : { TEXT("Linux"), TEXT("Windows"), TEXT("Mac") })
			{
				Paths.Add(FPaths::Combine(Engine, Dir, Platform, FString(Platform) + TEXT("SubmitTool.ini")));
			}
		}
		return Paths;
	}

	// Why a shipped Lore layer value is not fit to ship, or empty.
	FString EvaluateShippedLoreValues(const FString& InLayerName, const FMergedConfig& InLayer)
	{
		const TMap<FString, TArray<FString>>* Lore = InLayer.Find(TEXT("SubmitTool.Lore"));
		if (Lore == nullptr)
		{
			return FString();
		}
		TArray<FString> Problems;
		// Branch protection is the server's; these keys are no longer read, so a shipped value would mislead.
		for (const TCHAR* Removed : { TEXT("BranchAllowlist"), TEXT("ProtectedBranches") })
		{
			if (Lore->Contains(Removed))
			{
				Problems.Add(FString::Printf(TEXT("%s is set, but SubmitTool does not gate branches"), Removed));
			}
		}
		if (const TArray<FString>* Base = Lore->Find(TEXT("ReviewBaseBranch")))
		{
			for (const FString& Value : *Base)
			{
				// Lore user branches are named "<user>/<name>"; official branches have no "/".
				const FString Branch = Value.TrimQuotes();
				if (Branch.Contains(TEXT("/")))
				{
					Problems.Add(FString::Printf(TEXT("ReviewBaseBranch=%s looks like a personal branch"), *Value));
				}
			}
		}
		return Problems.IsEmpty() ? FString() : FString::Printf(TEXT("%s: %s"), *InLayerName, *FString::Join(Problems, TEXT("; ")));
	}

	// Enabled validator and presubmit sections whose values need Perforce.
	TArray<FString> FindPerforceArguments(const FMergedConfig& InMerged)
	{
		const TCHAR* Tokens[] = { TEXT("$(CL)"), TEXT("$(CLIENT)"), TEXT("$(USER)"), TEXT("$(SERVER)"), TEXT("-p4"), TEXT("--p4-"), TEXT("-SCCProvider=Perforce") };
		TArray<FString> Found;
		for (const TPair<FString, TMap<FString, TArray<FString>>>& Section : InMerged)
		{
			if (!Section.Key.StartsWith(TEXT("Validator.")) && !Section.Key.StartsWith(TEXT("PresubmitOperation.")))
			{
				continue;
			}
			const TArray<FString>* Disabled = Section.Value.Find(TEXT("bIsDisabled"));
			if (Disabled != nullptr && !Disabled->IsEmpty() && Disabled->Last().TrimQuotes().ToBool())
			{
				continue;
			}
			for (const TPair<FString, TArray<FString>>& Key : Section.Value)
			{
				for (const FString& Value : Key.Value)
				{
					for (const TCHAR* Token : Tokens)
					{
						if (Value.Contains(Token, ESearchCase::IgnoreCase))
						{
							Found.Add(FString::Printf(TEXT("[%s] %s contains %s"), *Section.Key, *Key.Key, Token));
						}
					}
				}
			}
		}
		return Found;
	}
}

GROUP_TEST_CASE("LoreSafetyPolicy", "SubmitTool::Lore::BranchPolicy::No branch is refused by name or metadata", "[SubmitTool][Lore]")
{
	using namespace LoreSafetyPolicyTestHelpers;

	// Which branches accept a push is the server's branch protection. The gate allows a branch with
	// Perforce metadata, one whose metadata was not read, and names the official branch patterns match.
	FLoreParameters Parameters;
	Parameters.OfficialBranchPatterns = { TEXT("main"), TEXT("Release-*"), TEXT("Dev-*") };
	FLoreSubmitGate Gate;
	Gate.bStateKnown = true;
	Gate.NumFiles = 1;
	Gate.Description = TEXT("Title\n\nBody");
	Gate.Sync.bRemoteAnswered = true;
	Gate.Sync.bRemoteBranchExists = true;
	Gate.Sync.LocalHeadRevision = TEXT("aaaa");
	Gate.Sync.RemoteHeadRevision = TEXT("aaaa");
	Gate.BranchName = TEXT("dev/mirror");
	Gate.Official = MakeReadBranch(TEXT("dev/mirror"), TEXT("//Depot/Dev-Mirror"));
	CHECK_EQUALS(TEXT("p4-stream metadata allowed"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Parameters), FString());
	Gate.Official = MakeReadBranch(TEXT("dev/mirror"), TEXT(""), TEXT("//Depot/Virtual"));
	CHECK_EQUALS(TEXT("p4-depot-path metadata allowed"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Parameters), FString());
	Gate.Official = FLoreOfficialBranch();
	CHECK_EQUALS(TEXT("unread metadata allowed"), FLoreChangelistService::EvaluateSubmitRefusal(Gate, Parameters), FString());
	for (const TCHAR* Branch : { TEXT("user/feature"), TEXT("main"), TEXT("Main"), TEXT("Release-42.10"), TEXT("Dev-Main"), TEXT("team/locked-a") })
	{
		Gate.BranchName = Branch;
		Gate.Official = MakeReadBranch(Branch);
		const FString Reason = FLoreChangelistService::EvaluateSubmitRefusal(Gate, Parameters);
		CHECK_MESSAGE(*FString::Printf(TEXT("%s without metadata gave '%s'"), Branch, *Reason), Reason.IsEmpty());
	}
}

GROUP_TEST_CASE("LoreSafetyPolicy", "SubmitTool::Lore::Config::No branch gating keys exist", "[SubmitTool][Lore]")
{
	const UScriptStruct* Struct = FLoreParameters::StaticStruct();
	REQUIRE(Struct != nullptr);
	CHECK_EQUALS(TEXT("no BranchAllowlist property"), Struct->FindPropertyByName(TEXT("BranchAllowlist")) == nullptr, true);
	CHECK_EQUALS(TEXT("no ProtectedBranches property"), Struct->FindPropertyByName(TEXT("ProtectedBranches")) == nullptr, true);
	// The lookup itself finds a property that exists.
	CHECK_EQUALS(TEXT("OfficialBranchPatterns property"), Struct->FindPropertyByName(TEXT("OfficialBranchPatterns")) != nullptr, true);
}

GROUP_TEST_CASE("LoreSafetyPolicy", "SubmitTool::Lore::OfficialBranch::An unreadable branch does not end the walk", "[SubmitTool][Lore]")
{
	using namespace LoreSafetyPolicyTestHelpers;

	SECTION("the stack goes on past the unreadable parent")
	{
		FGraph Graph;
		Graph.Add(TEXT("user/tests"), TEXT("user/dev"), FString(), { TEXT("user/dev"), TEXT("user/base"), TEXT("main") })
			.Add(TEXT("user/dev"), TEXT("user/base"))
			.Add(TEXT("user/base"), TEXT("main"))
			.Add(TEXT("main"), FString(), TEXT("//Depot/Main"));
		Graph.Failing.Add(TEXT("user/dev"));
		const FLoreOfficialBranch Official = Graph.Resolve(MakeMirrorParameters());
		CHECK_EQUALS(TEXT("metadata found further up"), Official.Source == ELoreOfficialBranchSource::Metadata, true);
		CHECK_EQUALS_SENSITIVE(TEXT("official"), Official.Branch, FString(TEXT("main")));
		CHECK_EQUALS_SENSITIVE(TEXT("root"), Official.DepotRoot, FString(TEXT("//Depot/Main/")));
		CHECK_EQUALS(TEXT("read from the stack"), Official.ChainSource == ELoreBranchChainSource::Stack, true);
		CHECK_EQUALS_SENSITIVE(TEXT("lex"), FString(LexToString(Official.ChainSource)), FString(TEXT("stack")));
		CHECK_EQUALS_SENSITIVE(TEXT("chain skips it"), FString::Join(Official.Chain, TEXT(">")), FString(TEXT("user/tests>user/base>main")));
		CHECK_EQUALS(TEXT("no error"), Official.Error.IsEmpty(), true);
		CHECK(FLoreOfficialBranchResolver::Describe(Official).Contains(TEXT("(read from stack)")));
	}

	SECTION("without a stack the branches read so far decide")
	{
		FGraph Graph;
		Graph.Add(TEXT("user/tests"), TEXT("Release-42.10")).Add(TEXT("Release-42.10"), TEXT("user/hidden")).Add(TEXT("user/hidden"), TEXT("main")).Add(TEXT("main"), FString(), TEXT("//Depot/Main"));
		Graph.Failing.Add(TEXT("user/hidden"));
		const FLoreOfficialBranch Official = Graph.Resolve(MakeMirrorParameters());
		CHECK_EQUALS(TEXT("pattern over the nodes read"), Official.Source == ELoreOfficialBranchSource::Pattern, true);
		CHECK_EQUALS_SENSITIVE(TEXT("official"), Official.Branch, FString(TEXT("Release-42.10")));
		CHECK_EQUALS(TEXT("partial"), Official.ChainSource == ELoreBranchChainSource::Partial, true);
		CHECK_EQUALS_SENSITIVE(TEXT("lex"), FString(LexToString(Official.ChainSource)), FString(TEXT("partial")));
	}

	SECTION("every stack entry unreadable")
	{
		FGraph Graph;
		Graph.Add(TEXT("user/tests"), TEXT("user/dev"), FString(), { TEXT("user/dev"), TEXT("main") }).Add(TEXT("user/dev"), TEXT("main")).Add(TEXT("main"), FString(), TEXT("//Depot/Main"));
		Graph.Failing.Add(TEXT("user/dev"));
		Graph.Failing.Add(TEXT("main"));
		const FLoreOfficialBranch Official = Graph.Resolve(MakeMirrorParameters());
		CHECK_EQUALS(TEXT("nothing official"), Official.Source == ELoreOfficialBranchSource::None, true);
		CHECK_EQUALS(TEXT("no root"), Official.DepotRoot.IsEmpty(), true);
		CHECK_EQUALS(TEXT("two warnings"), Official.Warnings.FilterByPredicate([](const FString& W) { return W.Contains(TEXT("could not read")); }).Num(), 2);
	}
}

GROUP_TEST_CASE("LoreSafetyPolicy", "SubmitTool::Lore::OfficialBranch::Nearest official branch for an un-mirrored release branch", "[SubmitTool][Lore]")
{
	using namespace LoreSafetyPolicyTestHelpers;
	// The live shape: a user branch off Release-42.10, which has no metadata, whose chain reaches main with metadata.
	FGraph Graph;
	Graph.Add(TEXT("user/fix"), TEXT("Release-42.10")).Add(TEXT("Release-42.10"), TEXT("Release-42.00")).Add(TEXT("Release-42.00"), TEXT("main")).Add(TEXT("main"), FString(), TEXT("//Depot/Main"));
	const FLoreOfficialBranch Official = Graph.Resolve(MakeMirrorParameters());
	CHECK_EQUALS(TEXT("pattern"), Official.Source == ELoreOfficialBranchSource::Pattern, true);
	CHECK_EQUALS_SENSITIVE(TEXT("official"), Official.Branch, FString(TEXT("Release-42.10")));
	CHECK_EQUALS_SENSITIVE(TEXT("root from OfficialBranchDepotRoots"), Official.DepotRoot, FString(TEXT("//Depot/Release-42.10/")));
	CHECK_EQUALS_SENSITIVE(TEXT("root source"), Official.DepotRootSource, FString(TEXT("config")));
	CHECK_EQUALS(TEXT("full chain"), Official.ChainSource == ELoreBranchChainSource::Parents, true);
}

GROUP_TEST_CASE("LoreSafetyPolicy", "SubmitTool::Lore::SubmitGate::A depot root is required when configured", "[SubmitTool][Lore]")
{
	using namespace LoreSafetyPolicyTestHelpers;
	FLoreParameters Parameters;
	FLoreOfficialBranch NoRoot = MakeReadBranch(TEXT("user/x"));
	FLoreOfficialBranch WithRoot = MakeReadBranch(TEXT("user/x"));
	WithRoot.DepotRoot = TEXT("//Depot/Main/");

	CHECK_EQUALS(TEXT("off: allowed"), FLoreChangelistService::EvaluateOfficialDepotRoot(Parameters, NoRoot).IsEmpty(), true);
	Parameters.bRequireOfficialDepotRoot = true;
	const FString Reason = FLoreChangelistService::EvaluateOfficialDepotRoot(Parameters, NoRoot);
	CHECK_MESSAGE(*Reason, Reason.Contains(TEXT("bRequireOfficialDepotRoot")) && Reason.Contains(TEXT("user/x")));
	CHECK_EQUALS(TEXT("root known"), FLoreChangelistService::EvaluateOfficialDepotRoot(Parameters, WithRoot).IsEmpty(), true);
	Parameters.DepotPathPrefix = TEXT("//Depot/Fixed/");
	CHECK_EQUALS(TEXT("explicit prefix"), FLoreChangelistService::EvaluateOfficialDepotRoot(Parameters, NoRoot).IsEmpty(), true);
	Parameters.DepotPathPrefix.Reset();

	FLoreSubmitGate Gate;
	Gate.bStateKnown = true;
	Gate.NumFiles = 1;
	Gate.BranchName = TEXT("user/x");
	Gate.Description = TEXT("Title");
	Gate.Sync.bRemoteAnswered = true;
	Gate.Sync.bRemoteBranchExists = true;
	Gate.Official = NoRoot;
	CHECK(FLoreChangelistService::EvaluateSubmitRefusal(Gate, Parameters).Contains(TEXT("no depot root is known")));
	Gate.Official = WithRoot;
	CHECK(FLoreChangelistService::EvaluateSubmitRefusal(Gate, Parameters).IsEmpty());
}

GROUP_TEST_CASE("LoreSafetyPolicy", "SubmitTool::Lore::SubmitGate::The committed revision must equal the validated set", "[SubmitTool][Lore]")
{
	using namespace LoreSafetyPolicyTestHelpers;
	const TArray<FSCFileRef> Validated = { MakeFile(TEXT("/ws/a/One.txt")), MakeFile(TEXT("/ws/a/Two.txt"), ESCFileState::Add), MakeFile(TEXT("/ws/b/Moved.txt"), ESCFileState::Add, TEXT("/ws/a/Old.txt")) };
	const TArray<FLoreCommittedEntry> Same = { MakeEntry(TEXT("/ws/b/Moved.txt"), ESCFileState::Add, true, TEXT("/ws/a/Old.txt")), MakeEntry(TEXT("/ws/a/Two.txt"), ESCFileState::Add), MakeEntry(TEXT("/ws/a/One.txt")) };
	CHECK_EQUALS(TEXT("same set in another order"), FLoreChangelistService::EvaluateCommittedDelta(Validated, Same).IsEmpty(), true);

	{
		TArray<FLoreCommittedEntry> Committed = Same;
		Committed.Add(MakeEntry(TEXT("/ws/a/empty"), ESCFileState::Add, false));
		const FString Reason = FLoreChangelistService::EvaluateCommittedDelta(Validated, Committed);
		CHECK_MESSAGE(*Reason, Reason.Contains(TEXT("folders or links changed: /ws/a/empty")));
	}
	{
		TArray<FLoreCommittedEntry> Committed = Same;
		Committed.Add(MakeEntry(TEXT("/ws/a/Staged.txt"), ESCFileState::Add));
		const FString Reason = FLoreChangelistService::EvaluateCommittedDelta(Validated, Committed);
		CHECK_MESSAGE(*Reason, Reason.Contains(TEXT("committed but not validated: /ws/a/Staged.txt")));
	}
	{
		// A case-only difference is another path on the remote.
		TArray<FLoreCommittedEntry> Committed = Same;
		Committed[2].Path = TEXT("/ws/a/one.txt");
		const FString Reason = FLoreChangelistService::EvaluateCommittedDelta(Validated, Committed);
		CHECK_MESSAGE(*Reason, Reason.Contains(TEXT("committed but not validated: /ws/a/one.txt")) && Reason.Contains(TEXT("validated but not committed: /ws/a/One.txt")));
	}
	{
		// The move source is part of the entry.
		TArray<FLoreCommittedEntry> Committed = Same;
		Committed[0].MovedFrom = TEXT("/ws/a/Other.txt");
		CHECK_EQUALS(TEXT("other move source"), FLoreChangelistService::EvaluateCommittedDelta(Validated, Committed).IsEmpty(), false);
		Committed[0].MovedFrom.Reset();
		CHECK_EQUALS(TEXT("move seen as a plain add"), FLoreChangelistService::EvaluateCommittedDelta(Validated, Committed).IsEmpty(), false);
	}
	{
		TArray<FLoreCommittedEntry> Committed = Same;
		Committed[1].State = ESCFileState::Edit;
		CHECK_EQUALS(TEXT("other state"), FLoreChangelistService::EvaluateCommittedDelta(Validated, Committed).IsEmpty(), false);
		Committed.RemoveAt(1);
		CHECK(FLoreChangelistService::EvaluateCommittedDelta(Validated, Committed).Contains(TEXT("validated but not committed: /ws/a/Two.txt")));
	}
}

GROUP_TEST_CASE("LoreSafetyPolicy", "SubmitTool::Lore::SubmitGate::Unmarked edits next to the validated files refuse the commit", "[SubmitTool][Lore]")
{
	using namespace LoreSafetyPolicyTestHelpers;
	const TArray<FSCFileRef> Validated = { MakeFile(TEXT("/ws/Src/A.cpp")), MakeFile(TEXT("/ws/Src/B.cpp")), MakeFile(TEXT("/ws/Top.txt")), MakeFile(TEXT("/ws/Dst/C.cpp"), ESCFileState::Add, TEXT("/ws/Old/C.cpp")) };
	CHECK_EQUALS_SENSITIVE(TEXT("folders once, no root, move source folder"), FString::Join(FLoreChangelistService::MakeScanFolders(TEXT("/ws/"), Validated), TEXT(",")), FString(TEXT("Src,Dst,Old")));
	CHECK_EQUALS_SENSITIVE(TEXT("root without separator"), FString::Join(FLoreChangelistService::MakeScanFolders(TEXT("/ws"), Validated), TEXT(",")), FString(TEXT("Src,Dst,Old")));

	CHECK_EQUALS(TEXT("scan holds only the validated files"), FLoreChangelistService::EvaluateUnmarkedChanges(Validated, { MakeFile(TEXT("/ws/Src/A.cpp")), MakeFile(TEXT("/ws/Src/B.cpp")) }).IsEmpty(), true);
	const FString Reason = FLoreChangelistService::EvaluateUnmarkedChanges(Validated, { MakeFile(TEXT("/ws/Src/A.cpp")), MakeFile(TEXT("/ws/Src/A.h")), MakeFile(TEXT("/ws/Src/New.cpp"), ESCFileState::Add) });
	CHECK_MESSAGE(*Reason, Reason.Contains(TEXT("2 file(s)")) && Reason.Contains(TEXT("/ws/Src/A.h")) && Reason.Contains(TEXT("/ws/Src/New.cpp")));
}

GROUP_TEST_CASE("LoreSafetyPolicy", "SubmitTool::Lore::Config::Shipped Lore layers set no branch gating key and name no personal base", "[SubmitTool][Lore]")
{
	using namespace LoreSafetyPolicyTestHelpers;
	const TArray<FString> Paths = GetLoreLayerPaths();
	REQUIRE_MESSAGE(*FString::Printf(TEXT("public Lore layer at %s"), *Paths[0]), IFileManager::Get().FileExists(*Paths[0]));
	int32 Read = 0;
	for (const FString& Path : Paths)
	{
		FMergedConfig Layer;
		if (!MergeLayer(Path, Layer))
		{
			continue;
		}
		++Read;
		const FString Problem = EvaluateShippedLoreValues(Path, Layer);
		CHECK_MESSAGE(*Problem, Problem.IsEmpty());
	}
	CHECK(Read >= 1);

	// The check itself, on the values it must reject.
	FMergedConfig Personal;
	Personal.FindOrAdd(TEXT("SubmitTool.Lore")).Add(TEXT("ReviewBaseBranch"), { TEXT("\"someone/dev-branch\"") });
	Personal.FindOrAdd(TEXT("SubmitTool.Lore")).Add(TEXT("BranchAllowlist"), { TEXT("()") });
	Personal.FindOrAdd(TEXT("SubmitTool.Lore")).Add(TEXT("ProtectedBranches"), { TEXT("(\"main\")") });
	const FString Rejected = EvaluateShippedLoreValues(TEXT("example"), Personal);
	CHECK_MESSAGE(*Rejected, Rejected.Contains(TEXT("BranchAllowlist")) && Rejected.Contains(TEXT("ProtectedBranches")) && Rejected.Contains(TEXT("personal branch")));
	FMergedConfig Official;
	Official.FindOrAdd(TEXT("SubmitTool.Lore")).Add(TEXT("ReviewBaseBranch"), { TEXT("\"main\"") });
	Official.FindOrAdd(TEXT("SubmitTool.Lore")).Add(TEXT("OfficialBranchPatterns"), { TEXT("(\"main\")") });
	CHECK_EQUALS(TEXT("official base, no gating key"), EvaluateShippedLoreValues(TEXT("example"), Official).IsEmpty(), true);
}

GROUP_TEST_CASE("LoreSafetyPolicy", "SubmitTool::Lore::Config::The deployed Lore layer reads like the source layers", "[SubmitTool][Lore]")
{
	using namespace LoreSafetyPolicyTestHelpers;
	const TArray<FString> Paths = GetLoreLayerPaths();
	const int32 PerRoot = Paths.Num() / 2;
	const auto ReadLore = [](const FConfigFile& InFile)
	{
		FLoreParameters Parameters;
		if (const FConfigSection* Section = InFile.FindSection(TEXT("SubmitTool.Lore")))
		{
			FStringOutputDevice Errors;
			FLoreParameters::StaticStruct()->ImportText(*FSubmitToolCoreUtils::SectionToText(*Section), &Parameters, nullptr, 0, &Errors, FLoreParameters::StaticStruct()->GetName());
		}
		return Parameters;
	};
	for (int32 Index = 0; Index < PerRoot; ++Index)
	{
		const FString& Public = Paths[Index];
		const FString& Restricted = Paths[PerRoot + Index];
		// SubmitTool.xml copies the NotForLicensees tree over the public one before staging.
		const FString& Deployed = IFileManager::Get().FileExists(*Restricted) ? Restricted : Public;

		FMergedConfig SourceMerged;
		MergeLayer(Public, SourceMerged);
		MergeLayer(Restricted, SourceMerged);
		FMergedConfig DeployedMerged;
		MergeLayer(Deployed, DeployedMerged);
		for (const TPair<FString, TMap<FString, TArray<FString>>>& Section : SourceMerged)
		{
			// Compared as parameters below: keys left at their code default need not be repeated.
			if (Section.Key == TEXT("SubmitTool.Lore"))
			{
				continue;
			}
			const TMap<FString, TArray<FString>>* DeployedSection = DeployedMerged.Find(Section.Key);
			for (const TPair<FString, TArray<FString>>& Key : Section.Value)
			{
				const TArray<FString>* Value = DeployedSection ? DeployedSection->Find(Key.Key) : nullptr;
				CHECK_MESSAGE(*FString::Printf(TEXT("%s: [%s] %s is lost in the deployed layer"), *Restricted, *Section.Key, *Key.Key), Value != nullptr && *Value == Key.Value);
			}
		}

		FConfigFile SourceFile;
		for (const FString& Path : { Public, Restricted })
		{
			if (IFileManager::Get().FileExists(*Path))
			{
				SourceFile.Combine(Path);
			}
		}
		FConfigFile DeployedFile;
		if (IFileManager::Get().FileExists(*Deployed))
		{
			DeployedFile.Combine(Deployed);
		}
		const FLoreParameters SourceParameters = ReadLore(SourceFile);
		const FLoreParameters DeployedParameters = ReadLore(DeployedFile);
		CHECK_MESSAGE(*FString::Printf(TEXT("%s: [SubmitTool.Lore] differs from the source layers"), *Restricted), FLoreParameters::StaticStruct()->CompareScriptStruct(&SourceParameters, &DeployedParameters, PPF_None));
	}
}

GROUP_TEST_CASE("LoreSafetyPolicy", "SubmitTool::Lore::Config::No enabled validator needs Perforce arguments on Lore", "[SubmitTool][Lore]")
{
	using namespace LoreSafetyPolicyTestHelpers;
	for (const TCHAR* Platform : { TEXT("Linux"), TEXT("Windows"), TEXT("Mac") })
	{
		FMergedConfig Merged;
		const TArray<FString> Paths = GetShippedLorePaths(Platform);
		REQUIRE_MESSAGE(*FString::Printf(TEXT("base config at %s"), *Paths[0]), MergeLayer(Paths[0], Merged));
		for (int32 Index = 1; Index < Paths.Num(); ++Index)
		{
			MergeLayer(Paths[Index], Merged);
		}
		for (const FString& Found : FindPerforceArguments(Merged))
		{
			CHECK_MESSAGE(*FString::Printf(TEXT("%s: %s"), Platform, *Found), false);
		}
	}

	// The check itself.
	FMergedConfig Sample;
	Sample.FindOrAdd(TEXT("Validator.Needs")).Add(TEXT("ExecutableArguments"), { TEXT("-cl=$(CL) -SCCProvider=Perforce") });
	Sample.FindOrAdd(TEXT("Validator.Off")).Add(TEXT("ExecutableArguments"), { TEXT("-p4port=$(SERVER)") });
	Sample.FindOrAdd(TEXT("Validator.Off")).Add(TEXT("bIsDisabled"), { TEXT("true") });
	Sample.FindOrAdd(TEXT("Validator.Fine")).Add(TEXT("ExecutableArguments"), { TEXT("-root=$(root)") });
	const TArray<FString> Found = FindPerforceArguments(Sample);
	CHECK_EQUALS(TEXT("two tokens in the enabled section only"), Found.Num(), 2);
}

#endif
