// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "CrossRig/RigMapperMappingProposer.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "RigMapperDefinition.h"
#include "RigMapperEditorLog.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS

/**
 * Step 0 of the mapping solver: measure before tuning.
 *
 * Scores FRigMapperMappingProposer against the hand-authored definitions in Content/Definitions/Raw, one at a
 * time, with the definition under test LEFT OUT of the evidence. This is a tracked report, not a gate: it fails
 * only when the setup is broken (too few definitions load), never on a score.
 *
 * Gate validity. The answer key for a definition D comes from D alone (probing D's own response); the solver
 * sees only the OTHER Raw definitions plus the names of D's inputs and outputs. Baked and Links are excluded
 * entirely: each Baked definition is a composite of Raw definitions (see the Links assets), so it can contain D
 * and would hand the solver D's answers. What this guarantees: the solver never reads D, nor anything computed
 * from D. What it does NOT guarantee: independence of authorship. Other Raw definitions may have been written
 * by the same people, from the same reference poses, or derived from D by hand (an inverse, a composite), and
 * then a chain through them reproduces D without that being a leak this test can see. The score therefore
 * measures "how much of D can be rebuilt from every other existing definition and from names" - exactly the
 * situation of a new rig pair in production - and is an upper bound on what a truly novel rig would get.
 *
 * Two modes are reported. "loo" leaves out D only. "strict" also leaves out D's siblings, because the corpus has
 * near-duplicates (an inverse, a variant for another rig, an inferred derivation) that carry D's answers:
 *	- every other definition over the same two rigs, in either direction (RM_MHH_CDH for RM_CDH_MHH);
 *	- every derived definition, whatever its rigs: a name ending in _inferred or with a _for<Rig> suffix
 *	  (RM_MHH_CDH_inferred, RM_CDH_MHH_forFNL). What they were derived from is not recorded, so they are assumed
 *	  to possibly contain anything.
 * Siblings are derived from the RM_<SourceRig>_<TargetRig>[_<Suffix>] naming every definition in the corpus uses,
 * not from a table: a table goes stale silently when a definition is added, a naming rule does not. A name that
 * does not follow the convention has no siblings (logged), so strict degrades to loo for it rather than guessing.
 * Strict is the more honest estimate; loo is kept for comparison with earlier runs.
 *
 * The engine's rules were designed against this corpus, so neither mode is an independent estimate. The
 * sensitivity block reruns the totals with each ranking constant at half and double its value, to show whether the
 * default sits on a plateau or a peak. Pass -RigMapperSolverReportVerbose to log one line per top-1 miss.
 */
namespace UE::RigMapper::CrossRig::Tests::SolverReport
{
	static const TCHAR* ReportPrefix = TEXT("RigMapperSolverReport|");

	// Fewer than this many Raw definitions means the content is missing, not that the solver is bad.
	static constexpr int32 MinDefinitions = 10;

	/**
	 * An output counts as ground truth only when one input dominates it: its strongest single-input response
	 * carries at least this share of the summed single-input responses. Correctives (silent to every single
	 * input) and blends of several inputs are excluded, since a per-channel row cannot be right or wrong about them.
	 */
	static constexpr double DominantShare = 0.8;

	static const TCHAR* const KnownRawDefinitions[] =
	{
		TEXT("/RigMapper/Definitions/Raw/RM_CDH_CDL.RM_CDH_CDL"),
		TEXT("/RigMapper/Definitions/Raw/RM_CDH_FNM.RM_CDH_FNM"),
		TEXT("/RigMapper/Definitions/Raw/RM_CDL_CDH.RM_CDL_CDH"),
		TEXT("/RigMapper/Definitions/Raw/RM_FNH_FNL.RM_FNH_FNL"),
		TEXT("/RigMapper/Definitions/Raw/RM_FNH_FNM.RM_FNH_FNM"),
		TEXT("/RigMapper/Definitions/Raw/RM_FNL_CDH.RM_FNL_CDH"),
		TEXT("/RigMapper/Definitions/Raw/RM_FNL_FNH.RM_FNL_FNH"),
		TEXT("/RigMapper/Definitions/Raw/RM_FNM_FNH.RM_FNM_FNH"),
		TEXT("/RigMapper/Definitions/Raw/RM_FNM_FNL.RM_FNM_FNL"),
		TEXT("/RigMapper/Definitions/Raw/RM_MHH_CDH.RM_MHH_CDH"),
		TEXT("/RigMapper/Definitions/Raw/RM_MHH_FNM.RM_MHH_FNM"),
		TEXT("/RigMapper/Definitions/Raw/RM_MHH_MHL.RM_MHH_MHL"),
		TEXT("/RigMapper/Definitions/Raw/RM_MHL_MHH.RM_MHL_MHH")
	};

	/** Raw definition paths: every RigMapperDefinition the asset registry lists under Raw, plus the known list. */
	static TArray<FString> GatherRawDefinitionPaths()
	{
		TArray<FString> Paths;
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		FARFilter Filter;
		Filter.ClassPaths.Add(URigMapperDefinition::StaticClass()->GetClassPathName());
		Filter.bRecursiveClasses = true;
		Filter.PackagePaths.Add(TEXT("/RigMapper/Definitions/Raw"));
		TArray<FAssetData> Assets;
		Registry.GetAssets(Filter, Assets);
		for (const FAssetData& Asset : Assets)
		{
			Paths.AddUnique(Asset.GetObjectPathString());
		}
		for (const TCHAR* Known : KnownRawDefinitions)
		{
			Paths.AddUnique(Known);
		}
		Paths.Sort([](const FString& InA, const FString& InB)
		{
			return InA.Compare(InB, ESearchCase::CaseSensitive) < 0;
		});
		return Paths;
	}

	/**
	 * Ground truth for one definition: source channel -> every output it dominates.
	 * Probed exactly like the solver probes evidence (each input at +1 and -1 from neutral), but on the
	 * definition under test only.
	 */
	static TRigMapperNameMap<TArray<FString>> BuildGroundTruth(URigMapperDefinition* InDefinition, double InMinResponse)
	{
		TRigMapperNameMap<TArray<FString>> GroundTruth;
		FRigMapperDefinitionProbe Probe(InDefinition);
		if (!Probe.IsValid())
		{
			return GroundTruth;
		}

		struct FDriverShare
		{
			FString Input;
			double Magnitude = 0.0;
		};
		TRigMapperNameMap<TArray<FDriverShare>> SharesPerOutput;
		const float ProbeValues[] = { 1.0f, -1.0f };
		for (const FString& Input : InDefinition->Inputs)
		{
			for (const float ProbeValue : ProbeValues)
			{
				TArray<FRigMapperProbeResponse> Responses;
				if (!Probe.ProbeSingle(Input, ProbeValue, InMinResponse, Responses))
				{
					continue;
				}
				for (const FRigMapperProbeResponse& Response : Responses)
				{
					TArray<FDriverShare>& Shares = SharesPerOutput.FindOrAdd(Response.Output);
					FDriverShare* Share = Shares.FindByPredicate([&Input](const FDriverShare& InShare)
					{
						return InShare.Input.Equals(Input, ESearchCase::CaseSensitive);
					});
					if (!Share)
					{
						Share = &Shares.AddDefaulted_GetRef();
						Share->Input = Input;
					}
					Share->Magnitude = FMath::Max(Share->Magnitude, FMath::Abs(Response.Delta));
				}
			}
		}

		for (const TPair<FString, TArray<FDriverShare>>& Pair : SharesPerOutput)
		{
			double Total = 0.0;
			const FDriverShare* Best = nullptr;
			for (const FDriverShare& Share : Pair.Value)
			{
				Total += Share.Magnitude;
				if (!Best || Share.Magnitude > Best->Magnitude)
				{
					Best = &Share;
				}
			}
			if (Best && Total > 0.0 && Best->Magnitude >= DominantShare * Total)
			{
				GroundTruth.FindOrAdd(Best->Input).AddUnique(Pair.Key);
			}
		}
		return GroundTruth;
	}

	static bool ContainsExact(const TArray<FString>& InNames, const FString& InName)
	{
		return InNames.ContainsByPredicate([&InName](const FString& InCandidate)
		{
			return InCandidate.Equals(InName, ESearchCase::CaseSensitive);
		});
	}

	/** RM_<SourceRig>_<TargetRig>[_<Suffix>...]: the two rig tags and whether the name marks a derived definition. */
	struct FDefinitionNaming
	{
		FString RigA;
		FString RigB;
		bool bDerived = false;

		bool IsValid() const
		{
			return !RigA.IsEmpty() && !RigB.IsEmpty();
		}
	};

	static FDefinitionNaming ParseDefinitionNaming(const FString& InName)
	{
		FDefinitionNaming Naming;
		TArray<FString> Parts;
		InName.ParseIntoArray(Parts, TEXT("_"), true);
		if (Parts.Num() < 3 || !Parts[0].Equals(TEXT("RM"), ESearchCase::CaseSensitive))
		{
			return Naming;
		}
		Naming.RigA = Parts[1];
		Naming.RigB = Parts[2];
		for (int32 Index = 3; Index < Parts.Num(); ++Index)
		{
			const FString& Suffix = Parts[Index];
			const bool bInferred = Suffix.Equals(TEXT("inferred"), ESearchCase::IgnoreCase);
			const bool bForRig = Suffix.Len() > 3 && Suffix.StartsWith(TEXT("for"), ESearchCase::CaseSensitive) && FChar::IsUpper(Suffix[3]);
			Naming.bDerived |= bInferred || bForRig;
		}
		return Naming;
	}

	/** True when InOther must be left out with InUnderTest in strict mode. See the file comment for the rule. */
	static bool IsSibling(const FDefinitionNaming& InUnderTest, const FDefinitionNaming& InOther)
	{
		if (!InUnderTest.IsValid() || !InOther.IsValid())
		{
			return false;
		}
		if (InOther.bDerived)
		{
			return true;
		}
		const bool bSameDirection = InUnderTest.RigA.Equals(InOther.RigA, ESearchCase::CaseSensitive)
			&& InUnderTest.RigB.Equals(InOther.RigB, ESearchCase::CaseSensitive);
		const bool bInverse = InUnderTest.RigA.Equals(InOther.RigB, ESearchCase::CaseSensitive)
			&& InUnderTest.RigB.Equals(InOther.RigA, ESearchCase::CaseSensitive);
		return bSameDirection || bInverse;
	}

	struct FScore
	{
		int32 Sources = 0;
		int32 Top1 = 0;
		int32 Top3 = 0;
		int32 NoProposal = 0;
		int32 Direct = 0;
		int32 Chained = 0;
		int32 Semantic = 0;

		void Accumulate(const FScore& InOther)
		{
			Sources += InOther.Sources;
			Top1 += InOther.Top1;
			Top3 += InOther.Top3;
			NoProposal += InOther.NoProposal;
			Direct += InOther.Direct;
			Chained += InOther.Chained;
			Semantic += InOther.Semantic;
		}
	};

	static FString DescribeCandidate(const FRigMapperProposalCandidate& InCandidate)
	{
		return FString::Printf(TEXT("%s:%s:%.3f"), *InCandidate.TargetName, *LexToString(InCandidate.Evidence), InCandidate.Confidence);
	}

	/** One log line for a top-1 miss: what was proposed, with what evidence, and what the answer key says. */
	static FString FormatMiss(const FString& InMode, const FString& InDefinition, const FRigMapperProposalRow& InRow,
		const TArray<FString>& InTruth)
	{
		const bool bProposed = InRow.Status == ERigMapperProposalStatus::Proposed;
		TArray<FString> Alternatives;
		for (const FRigMapperProposalCandidate& Alternative : InRow.Alternatives)
		{
			Alternatives.Add(DescribeCandidate(Alternative));
		}
		return FString::Printf(TEXT("RigMapperSolverReportMiss|%s|%s|%s|%s|%s|%s|%s|%s|%s"),
			*InMode, *InDefinition, *InRow.GetSourceName(), *LexToString(InRow.Status),
			bProposed ? *LexToString(InRow.Proposed.Evidence) : TEXT("-"),
			bProposed ? *FString::Printf(TEXT("%.3f"), InRow.Proposed.Confidence) : TEXT("-"),
			bProposed ? *InRow.Proposed.TargetName : TEXT("-"),
			*FString::Join(Alternatives, TEXT(";")), *FString::Join(InTruth, TEXT(";")));
	}

	/**
	 * Scores one review per source row: top-1 and top-3 hit when a ranked target is one the source dominates.
	 * When OutMisses is set, appends one FormatMiss line per ground-truth source whose top-1 is not a hit.
	 */
	static FScore ScoreReview(const FRigMapperMappingReview& InReview, const TRigMapperNameMap<TArray<FString>>& InGroundTruth,
		const FString& InMode = FString(), const FString& InDefinition = FString(), TArray<FString>* OutMisses = nullptr)
	{
		FScore Score;
		for (const FRigMapperProposalRow& Row : InReview.Rows)
		{
			const TArray<FString>* Truth = InGroundTruth.Find(Row.GetSourceName());
			if (!Truth || Truth->IsEmpty())
			{
				continue;
			}
			++Score.Sources;
			if (Row.Status != ERigMapperProposalStatus::Proposed)
			{
				++Score.NoProposal;
				if (OutMisses)
				{
					OutMisses->Add(FormatMiss(InMode, InDefinition, Row, *Truth));
				}
				continue;
			}
			switch (Row.Proposed.Evidence)
			{
			case ERigMapperProposalEvidence::ExistingDefinition:
				++Score.Direct;
				break;
			case ERigMapperProposalEvidence::ChainedDefinitions:
				++Score.Chained;
				break;
			default:
				++Score.Semantic;
				break;
			}

			TArray<FString> Ranked;
			Ranked.Add(Row.Proposed.TargetName);
			for (const FRigMapperProposalCandidate& Alternative : Row.Alternatives)
			{
				Ranked.Add(Alternative.TargetName);
			}
			if (ContainsExact(*Truth, Ranked[0]))
			{
				++Score.Top1;
			}
			else if (OutMisses)
			{
				OutMisses->Add(FormatMiss(InMode, InDefinition, Row, *Truth));
			}
			for (int32 Index = 0; Index < Ranked.Num() && Index < 3; ++Index)
			{
				if (ContainsExact(*Truth, Ranked[Index]))
				{
					++Score.Top3;
					break;
				}
			}
		}
		return Score;
	}

	static FString Ratio(int32 InCount, int32 InTotal)
	{
		return InTotal > 0 ? FString::Printf(TEXT("%.3f"), static_cast<double>(InCount) / static_cast<double>(InTotal)) : FString(TEXT("n/a"));
	}

	// Top-1 hits among rows that were proposed: a reject is only a win if this rises.
	static FString Precision(const FScore& InScore)
	{
		return Ratio(InScore.Top1, InScore.Sources - InScore.NoProposal);
	}

	static FString FormatLine(const FString& InMode, const FString& InName, const FScore& InFull, const FScore& InSemantic)
	{
		return FString::Printf(TEXT("%s%s|%s|%d|%s|%s|%s|%s|%d|%d|%d|%s|%s|%s|%s"),
			ReportPrefix, *InMode, *InName, InFull.Sources,
			*Ratio(InFull.Top1, InFull.Sources), *Ratio(InFull.Top3, InFull.Sources), *Ratio(InFull.NoProposal, InFull.Sources),
			*Precision(InFull), InFull.Direct, InFull.Chained, InFull.Semantic,
			*Ratio(InSemantic.Top1, InSemantic.Sources), *Ratio(InSemantic.Top3, InSemantic.Sources),
			*Ratio(InSemantic.NoProposal, InSemantic.Sources), *Precision(InSemantic));
	}

	/** Everything about one definition under test that does not depend on the proposer's configuration. */
	struct FCase
	{
		URigMapperDefinition* Definition = nullptr;
		TArray<FString> Targets;
		TRigMapperNameMap<TArray<FString>> GroundTruth;
		TArray<URigMapperDefinition*> LeaveOneOut;
		TArray<URigMapperDefinition*> Strict;
	};

	struct FTotals
	{
		FScore LeaveOneOut;
		FScore Strict;
		FScore Semantic;
	};

	/**
	 * Runs every case with one proposer. When OutLines is set, appends the per-definition lines of both modes;
	 * when OutMisses is set, appends the per-miss lines.
	 */
	static FTotals RunCases(const FRigMapperMappingProposer& InProposer, const TArray<FCase>& InCases, TArray<FString>* OutLines,
		TArray<FString>* OutMisses)
	{
		FTotals Totals;
		TArray<FString> StrictLines;
		for (const FCase& Case : InCases)
		{
			const FString Name = Case.Definition->GetName();
			const TArray<FString>& Sources = Case.Definition->Inputs;
			const FRigMapperMappingReview LeaveOneOut = InProposer.Propose(Sources, Case.Targets, Case.LeaveOneOut);
			const FRigMapperMappingReview Strict = InProposer.Propose(Sources, Case.Targets, Case.Strict);
			const FRigMapperMappingReview SemanticOnly = InProposer.Propose(Sources, Case.Targets, TArray<URigMapperDefinition*>());

			const FScore LeaveOneOutScore = ScoreReview(LeaveOneOut, Case.GroundTruth, TEXT("loo"), Name, OutMisses);
			const FScore StrictScore = ScoreReview(Strict, Case.GroundTruth, TEXT("strict"), Name, OutMisses);
			const FScore SemanticScore = ScoreReview(SemanticOnly, Case.GroundTruth);
			Totals.LeaveOneOut.Accumulate(LeaveOneOutScore);
			Totals.Strict.Accumulate(StrictScore);
			Totals.Semantic.Accumulate(SemanticScore);
			if (OutLines)
			{
				OutLines->Add(FormatLine(TEXT("loo"), Name, LeaveOneOutScore, SemanticScore));
				StrictLines.Add(FormatLine(TEXT("strict"), Name, StrictScore, SemanticScore));
			}
		}
		if (OutLines)
		{
			OutLines->Add(FormatLine(TEXT("loo"), TEXT("TOTAL"), Totals.LeaveOneOut, Totals.Semantic));
			OutLines->Append(StrictLines);
			OutLines->Add(FormatLine(TEXT("strict"), TEXT("TOTAL"), Totals.Strict, Totals.Semantic));
		}
		return Totals;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRigMapperSolverReportTest,
	"RigMapper.CrossRig.SolverReport",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperSolverReportTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::CrossRig::Tests::SolverReport;

	TArray<TStrongObjectPtr<URigMapperDefinition>> Loaded;
	for (const FString& Path : GatherRawDefinitionPaths())
	{
		if (URigMapperDefinition* Definition = LoadObject<URigMapperDefinition>((UObject*)GetTransientPackage(), *Path))
		{
			Loaded.Add(TStrongObjectPtr<URigMapperDefinition>(Definition));
		}
		else
		{
			AddInfo(FString::Printf(TEXT("Raw definition '%s' did not load."), *Path));
		}
	}
	if (Loaded.Num() < MinDefinitions)
	{
		AddError(FString::Printf(TEXT("Setup problem: only %d Raw definitions loaded, at least %d expected."), Loaded.Num(), MinDefinitions));
		return false;
	}

	const FRigMapperMappingProposer Proposer;
	const bool bVerbose = FParse::Param(FCommandLine::Get(), TEXT("RigMapperSolverReportVerbose"));

	TArray<FCase> Cases;
	for (const TStrongObjectPtr<URigMapperDefinition>& UnderTest : Loaded)
	{
		FCase& Case = Cases.AddDefaulted_GetRef();
		Case.Definition = UnderTest.Get();
		Case.Definition->Outputs.GetKeys(Case.Targets);
		Case.Targets.Append(Case.Definition->NullOutputs);
		Case.GroundTruth = BuildGroundTruth(Case.Definition, Proposer.GetConfig().MinResponse);

		const FDefinitionNaming Naming = ParseDefinitionNaming(Case.Definition->GetName());
		if (!Naming.IsValid())
		{
			AddInfo(FString::Printf(TEXT("'%s' does not follow RM_<Rig>_<Rig>: strict mode leaves out only the definition itself."),
				*Case.Definition->GetName()));
		}

		// The definition under test is never evidence; in strict mode, neither are its siblings.
		TArray<FString> Siblings;
		for (const TStrongObjectPtr<URigMapperDefinition>& Other : Loaded)
		{
			if (Other.Get() == Case.Definition)
			{
				continue;
			}
			Case.LeaveOneOut.Add(Other.Get());
			if (IsSibling(Naming, ParseDefinitionNaming(Other->GetName())))
			{
				Siblings.Add(Other->GetName());
			}
			else
			{
				Case.Strict.Add(Other.Get());
			}
		}
		UE_LOGF(LogRigMapperEditor, Display, "%lssiblings|%ls|%ls", ReportPrefix, *Case.Definition->GetName(),
			Siblings.IsEmpty() ? TEXT("none") : *FString::Join(Siblings, TEXT(";")));
	}

	TArray<FString> Lines;
	Lines.Add(FString::Printf(TEXT("%smode|definition|gt_sources|top1|top3|no_proposal|precision|direct_rows|chained_rows|semantic_rows"
		"|semantic_only_top1|semantic_only_top3|semantic_only_no_proposal|semantic_only_precision"), ReportPrefix));
	TArray<FString> Misses;
	const FTotals DefaultTotals = RunCases(Proposer, Cases, &Lines, bVerbose ? &Misses : nullptr);

	// Sensitivity: each ranking constant at half, default and double, everything else at default.
	struct FVariant
	{
		const TCHAR* Constant;
		double FRigMapperMappingProposerConfig::* Member;
	};
	const FVariant Variants[] =
	{
		{ TEXT("StrongSemanticScore"), &FRigMapperMappingProposerConfig::StrongSemanticScore },
		{ TEXT("RejectFloor"), &FRigMapperMappingProposerConfig::RejectFloor }
	};
	const double Scales[] = { 0.5, 1.0, 2.0 };
	for (const FVariant& Variant : Variants)
	{
		for (const double Scale : Scales)
		{
			FRigMapperMappingProposerConfig Config;
			Config.*Variant.Member *= Scale;
			const double Value = Config.*Variant.Member;
			const FTotals Totals = Scale == 1.0 ? DefaultTotals : RunCases(FRigMapperMappingProposer(Config), Cases, nullptr, nullptr);
			const FString Mode = FString::Printf(TEXT("sensitivity:%s=%.3f"), Variant.Constant, Value);
			Lines.Add(FormatLine(Mode + TEXT(":loo"), TEXT("TOTAL"), Totals.LeaveOneOut, Totals.Semantic));
			Lines.Add(FormatLine(Mode + TEXT(":strict"), TEXT("TOTAL"), Totals.Strict, Totals.Semantic));
		}
	}

	for (const FString& Line : Lines)
	{
		UE_LOGF(LogRigMapperEditor, Display, "%ls", *Line);
	}
	for (const FString& Miss : Misses)
	{
		UE_LOGF(LogRigMapperEditor, Display, "%ls", *Miss);
	}

	const FString ReportPath = FPaths::ProjectLogDir() / TEXT("RigMapperSolverReport.txt");
	if (FFileHelper::SaveStringToFile(FString::Join(Lines, TEXT("\n")) + TEXT("\n"), *ReportPath))
	{
		AddInfo(FString::Printf(TEXT("Solver report written to %s"), *ReportPath));
	}
	else
	{
		// The log already carries the table; an unwritable Saved folder is not a solver result.
		AddWarning(FString::Printf(TEXT("Could not write the solver report to %s"), *ReportPath));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
