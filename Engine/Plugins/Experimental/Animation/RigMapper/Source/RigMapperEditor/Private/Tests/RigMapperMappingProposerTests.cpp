// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#include "CrossRig/RigMapperMappingProposer.h"
#include "CrossRig/RigMapperPoseMappingService.h"
#include "RigMapperDefinition.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#if WITH_DEV_AUTOMATION_TESTS

/**
 * Small transient definitions, one feature each, so every expectation can be worked out by hand.
 * Names follow no real rig: the existing-definition paths must not depend on the semantic matcher agreeing,
 * so source and target names are chosen to share no tokens unless a test is about names.
 */
namespace UE::RigMapper::CrossRig::Tests::MappingProposer
{
	static URigMapperDefinition* NewDefinition(const TCHAR* InBaseName)
	{
		const FName Name = MakeUniqueObjectName(GetTransientPackage(), URigMapperDefinition::StaticClass(), FName(InBaseName));
		return NewObject<URigMapperDefinition>((UObject*)GetTransientPackage(), Name, RF_Transient);
	}

	// Validated exactly as the preview evaluator tests do, so the processor does not warn for every fixture.
	static URigMapperDefinition* MarkValidated(URigMapperDefinition* InDefinition)
	{
		InDefinition->Validate(nullptr);
		return InDefinition;
	}

	/** InOutput = InGain * InInput, through a weighted sum. */
	static URigMapperDefinition* MakeGainDefinition(const TCHAR* InBaseName, const FString& InInput, const FString& InOutput, double InGain)
	{
		URigMapperDefinition* Definition = NewDefinition(InBaseName);
		Definition->Inputs.Add(InInput);

		FRigMapperWsFeature Gain(FString::Printf(TEXT("Gain_%s"), *InOutput));
		Gain.Inputs.Add(InInput, InGain);
		if (InGain > 1.0)
		{
			Gain.Range.bHasUpperBound = true;
			Gain.Range.UpperBound = InGain;
		}
		else if (InGain < -1.0)
		{
			Gain.Range.bHasLowerBound = true;
			Gain.Range.LowerBound = InGain;
		}
		Definition->Features.WeightedSums.Add(Gain);
		Definition->Outputs.Add(InOutput, Gain.Name);

		return MarkValidated(Definition);
	}

	/** One input driving two outputs at the given gains. */
	static URigMapperDefinition* MakeSplitDefinition(const TCHAR* InBaseName, const FString& InInput,
		const FString& InOutputA, double InGainA, const FString& InOutputB, double InGainB)
	{
		URigMapperDefinition* Definition = NewDefinition(InBaseName);
		Definition->Inputs.Add(InInput);

		FRigMapperWsFeature GainA(FString::Printf(TEXT("Gain_%s"), *InOutputA));
		GainA.Inputs.Add(InInput, InGainA);
		Definition->Features.WeightedSums.Add(GainA);
		Definition->Outputs.Add(InOutputA, GainA.Name);

		FRigMapperWsFeature GainB(FString::Printf(TEXT("Gain_%s"), *InOutputB));
		GainB.Inputs.Add(InInput, InGainB);
		Definition->Features.WeightedSums.Add(GainB);
		Definition->Outputs.Add(InOutputB, GainB.Name);

		return MarkValidated(Definition);
	}

	/** InOutput = InInputA * InInputB: a corrective, silent unless both sources move. */
	static URigMapperDefinition* MakeCorrectiveDefinition(const TCHAR* InBaseName, const FString& InInputA, const FString& InInputB,
		const FString& InOutput)
	{
		URigMapperDefinition* Definition = NewDefinition(InBaseName);
		Definition->Inputs.Add(InInputA);
		Definition->Inputs.Add(InInputB);

		FRigMapperMultiplyFeature Product(FString::Printf(TEXT("Product_%s"), *InOutput));
		Product.Inputs.Add(InInputA);
		Product.Inputs.Add(InInputB);
		Definition->Features.Multiply.Add(Product);
		Definition->Outputs.Add(InOutput, Product.Name);

		return MarkValidated(Definition);
	}

	static FRigMapperAuthoringSide MakeSide(const TArray<FString>& InNames, double InNeutral)
	{
		FRigMapperAuthoringSide Side;
		for (const FString& Name : InNames)
		{
			FRigMapperAuthoringChannel& Channel = Side.Channels.AddDefaulted_GetRef();
			Channel.Name = Name;
			Channel.NeutralValue = InNeutral;
			Side.Neutral.SetValue(Name, InNeutral);
		}
		return Side;
	}

	static bool ContainsName(const TArray<FString>& InNames, const FString& InName)
	{
		return InNames.ContainsByPredicate([&InName](const FString& InCandidate)
		{
			return InCandidate.Equals(InName, ESearchCase::CaseSensitive);
		});
	}

	/** Every definition path the review mentions anywhere, for the left-out check. */
	static TArray<FString> GatherMentionedDefinitions(const FRigMapperMappingReview& InReview)
	{
		TArray<FString> Paths;
		const TArray<const TArray<FRigMapperProposalRow>*> RowLists = { &InReview.Rows, &InReview.CombinationRows };
		for (const TArray<FRigMapperProposalRow>* RowList : RowLists)
		{
			for (const FRigMapperProposalRow& Row : *RowList)
			{
				Paths.Append(Row.Proposed.DefinitionPaths);
				for (const FRigMapperProposalCandidate& Alternative : Row.Alternatives)
				{
					Paths.Append(Alternative.DefinitionPaths);
				}
			}
		}
		return Paths;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRigMapperMappingProposerDirectTest,
	"RigMapper.CrossRig.MappingProposerDirect",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperMappingProposerDirectTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::CrossRig::Tests::MappingProposer;

	URigMapperDefinition* Direct = MakeGainDefinition(TEXT("RM_Test_Direct"), TEXT("alpha_src"), TEXT("omega_dst"), 0.5);

	const FRigMapperMappingProposer Proposer;
	const FRigMapperMappingReview Review = Proposer.Propose({ TEXT("alpha_src") }, { TEXT("omega_dst"), TEXT("kappa_dst") }, { Direct });

	TestEqual(TEXT("One row per source channel"), Review.Rows.Num(), 1);
	const FRigMapperProposalRow* Row = Review.FindRow(TEXT("alpha_src"));
	if (!TestNotNull(TEXT("The source has a row"), Row))
	{
		return false;
	}
	TestTrue(TEXT("The row is proposed"), Row->Status == ERigMapperProposalStatus::Proposed);
	TestEqual(TEXT("The definition's target is proposed"), Row->Proposed.TargetName, FString(TEXT("omega_dst")));
	TestTrue(TEXT("Evidence is the existing definition"), Row->Proposed.Evidence == ERigMapperProposalEvidence::ExistingDefinition);
	if (TestEqual(TEXT("One definition on the path"), Row->Proposed.DefinitionPaths.Num(), 1))
	{
		TestEqual(TEXT("The path names the definition"), Row->Proposed.DefinitionPaths[0], Direct->GetPathName());
	}
	TestEqual(TEXT("Measured at one unit from neutral"), Row->Proposed.SourceDelta, 1.0);
	TestTrue(TEXT("The definition's response is carried, not 1:1"), FMath::IsNearlyEqual(Row->Proposed.TargetDelta, 0.5, 1.0e-4));
	TestTrue(TEXT("A sole direct target has full confidence"), FMath::IsNearlyEqual(Row->Proposed.Confidence, 1.0, 1.0e-6));
	TestFalse(TEXT("A single definition is not conflicting evidence"), Row->bConflictingEvidence);
	TestFalse(TEXT("Every row starts unticked"), Row->bTicked);

	// One definition driving two targets: both are evidence, ranked by response, and no conflict.
	URigMapperDefinition* Split = MakeSplitDefinition(TEXT("RM_Test_Split"), TEXT("alpha_src"), TEXT("omega_dst"), 1.0,
		TEXT("kappa_dst"), 0.25);
	const FRigMapperMappingReview SplitReview = Proposer.Propose({ TEXT("alpha_src") }, { TEXT("omega_dst"), TEXT("kappa_dst") }, { Split });
	if (const FRigMapperProposalRow* SplitRow = SplitReview.FindRow(TEXT("alpha_src")))
	{
		TestEqual(TEXT("The stronger response is proposed"), SplitRow->Proposed.TargetName, FString(TEXT("omega_dst")));
		if (TestEqual(TEXT("The weaker response is an alternative"), SplitRow->Alternatives.Num(), 1))
		{
			TestEqual(TEXT("Alternative target"), SplitRow->Alternatives[0].TargetName, FString(TEXT("kappa_dst")));
			TestTrue(TEXT("Alternative confidence is its share of the strongest response"),
				FMath::IsNearlyEqual(SplitRow->Alternatives[0].Confidence, 0.25, 1.0e-4));
		}
		TestFalse(TEXT("One definition with two targets is not a conflict"), SplitRow->bConflictingEvidence);
	}
	else
	{
		AddError(TEXT("Expected a row for alpha_src"));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRigMapperMappingProposerChainTest,
	"RigMapper.CrossRig.MappingProposerChain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperMappingProposerChainTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::CrossRig::Tests::MappingProposer;

	// alpha -> beta -> gamma, where only gamma is a target channel.
	URigMapperDefinition* First = MakeGainDefinition(TEXT("RM_Test_ChainFirst"), TEXT("alpha_src"), TEXT("beta_mid"), 1.0);
	URigMapperDefinition* Second = MakeGainDefinition(TEXT("RM_Test_ChainSecond"), TEXT("beta_mid"), TEXT("gamma_dst"), 2.0);

	const FRigMapperMappingProposer Proposer;
	{
		const FRigMapperMappingReview Review = Proposer.Propose({ TEXT("alpha_src") }, { TEXT("gamma_dst") }, { Second, First });
		const FRigMapperProposalRow* Row = Review.FindRow(TEXT("alpha_src"));
		if (TestNotNull(TEXT("The source has a row"), Row)
			&& TestTrue(TEXT("Chained row is proposed"), Row->Status == ERigMapperProposalStatus::Proposed))
		{
			TestEqual(TEXT("Chained target"), Row->Proposed.TargetName, FString(TEXT("gamma_dst")));
			TestTrue(TEXT("Evidence is a chain"), Row->Proposed.Evidence == ERigMapperProposalEvidence::ChainedDefinitions);
			if (TestEqual(TEXT("Two hops"), Row->Proposed.DefinitionPaths.Num(), 2))
			{
				TestEqual(TEXT("Applied first"), Row->Proposed.DefinitionPaths[0], First->GetPathName());
				TestEqual(TEXT("Applied second"), Row->Proposed.DefinitionPaths[1], Second->GetPathName());
			}
			TestTrue(TEXT("The chain's response composes the gains"), FMath::IsNearlyEqual(Row->Proposed.TargetDelta, 2.0, 1.0e-4));
			TestTrue(TEXT("One hop penalty"), FMath::IsNearlyEqual(Row->Proposed.Confidence, Proposer.GetConfig().HopPenalty, 1.0e-6));
		}
	}

	// Shortest chain first: a direct mapping to another target wins over the two-hop chain.
	URigMapperDefinition* Shortcut = MakeGainDefinition(TEXT("RM_Test_ChainShortcut"), TEXT("alpha_src"), TEXT("delta_dst"), 1.0);
	{
		const FRigMapperMappingReview Review = Proposer.Propose({ TEXT("alpha_src") }, { TEXT("gamma_dst"), TEXT("delta_dst") },
			{ First, Second, Shortcut });
		if (const FRigMapperProposalRow* Row = Review.FindRow(TEXT("alpha_src")))
		{
			TestEqual(TEXT("The direct mapping is proposed"), Row->Proposed.TargetName, FString(TEXT("delta_dst")));
			TestTrue(TEXT("Direct evidence"), Row->Proposed.Evidence == ERigMapperProposalEvidence::ExistingDefinition);
		}
		else
		{
			AddError(TEXT("Expected a row for alpha_src"));
		}
	}

	// Chain length 1 disables chaining, so the chain alone finds nothing.
	{
		FRigMapperMappingProposerConfig Config;
		Config.MaxChainLength = 1;
		const FRigMapperMappingProposer DirectOnly(Config);
		const FRigMapperMappingReview Review = DirectOnly.Propose({ TEXT("alpha_src") }, { TEXT("gamma_dst") }, { First, Second });
		if (const FRigMapperProposalRow* Row = Review.FindRow(TEXT("alpha_src")))
		{
			TestTrue(TEXT("A depth-bounded search does not reach a two-hop target"), Row->Status != ERigMapperProposalStatus::Proposed);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRigMapperMappingProposerCycleTest,
	"RigMapper.CrossRig.MappingProposerCycle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperMappingProposerCycleTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::CrossRig::Tests::MappingProposer;

	// alpha -> beta -> alpha: a cycle that never reaches the target channel.
	URigMapperDefinition* Forward = MakeGainDefinition(TEXT("RM_Test_CycleForward"), TEXT("alpha_src"), TEXT("beta_mid"), 1.0);
	URigMapperDefinition* Back = MakeGainDefinition(TEXT("RM_Test_CycleBack"), TEXT("beta_mid"), TEXT("alpha_src"), 1.0);

	FRigMapperMappingProposerConfig Config;
	Config.MaxChainLength = 16;
	const FRigMapperMappingProposer Proposer(Config);
	const FRigMapperMappingReview Review = Proposer.Propose({ TEXT("alpha_src") }, { TEXT("omega_dst") }, { Forward, Back });

	const FRigMapperProposalRow* Row = Review.FindRow(TEXT("alpha_src"));
	if (TestNotNull(TEXT("A cyclic definition set still yields a row"), Row))
	{
		TestTrue(TEXT("Nothing reachable and no similar name: unmatched"), Row->Status == ERigMapperProposalStatus::Unmatched);
		TestTrue(TEXT("Unmatched sources are listed explicitly"), ContainsName(Review.UnmatchedSources, TEXT("alpha_src")));
	}

	// The cycle must not shadow a real target reachable after it.
	URigMapperDefinition* Exit = MakeGainDefinition(TEXT("RM_Test_CycleExit"), TEXT("beta_mid"), TEXT("omega_dst"), 1.0);
	const FRigMapperMappingReview ExitReview = Proposer.Propose({ TEXT("alpha_src") }, { TEXT("omega_dst") }, { Forward, Back, Exit });
	if (const FRigMapperProposalRow* ExitRow = ExitReview.FindRow(TEXT("alpha_src")))
	{
		TestEqual(TEXT("The exit is found past the cycle"), ExitRow->Proposed.TargetName, FString(TEXT("omega_dst")));
		TestEqual(TEXT("Through two definitions"), ExitRow->Proposed.GetHopCount(), 2);
	}
	else
	{
		AddError(TEXT("Expected a row for alpha_src"));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRigMapperMappingProposerLeftOutTest,
	"RigMapper.CrossRig.MappingProposerLeftOut",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperMappingProposerLeftOutTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::CrossRig::Tests::MappingProposer;

	// The step 0 report leaves the definition under test out of the evidence. Prove that leaving it out
	// actually removes its answers rather than letting them through another path.
	URigMapperDefinition* UnderTest = MakeGainDefinition(TEXT("RM_Test_UnderTest"), TEXT("alpha_src"), TEXT("omega_dst"), 1.0);
	URigMapperDefinition* Other = MakeGainDefinition(TEXT("RM_Test_Other"), TEXT("theta_src"), TEXT("kappa_dst"), 1.0);

	const FRigMapperMappingProposer Proposer;
	const TArray<FString> Sources = { TEXT("alpha_src"), TEXT("theta_src") };
	const TArray<FString> Targets = { TEXT("omega_dst"), TEXT("kappa_dst") };

	const FRigMapperMappingReview WithIt = Proposer.Propose(Sources, Targets, { UnderTest, Other });
	const FRigMapperProposalRow* WithRow = WithIt.FindRow(TEXT("alpha_src"));
	TestTrue(TEXT("With the definition, its answer is found"),
		WithRow && WithRow->Status == ERigMapperProposalStatus::Proposed && WithRow->Proposed.TargetName == TEXT("omega_dst"));

	const FRigMapperMappingReview WithoutIt = Proposer.Propose(Sources, Targets, { Other });
	const FRigMapperProposalRow* WithoutRow = WithoutIt.FindRow(TEXT("alpha_src"));
	if (TestNotNull(TEXT("The source still has a row"), WithoutRow))
	{
		TestTrue(TEXT("Without the definition, its answer is gone"), WithoutRow->Status != ERigMapperProposalStatus::Proposed);
	}
	TestFalse(TEXT("The left-out definition is never cited"), ContainsName(GatherMentionedDefinitions(WithoutIt), UnderTest->GetPathName()));

	const FRigMapperProposalRow* OtherRow = WithoutIt.FindRow(TEXT("theta_src"));
	TestTrue(TEXT("The remaining definition still answers its own source"),
		OtherRow && OtherRow->Status == ERigMapperProposalStatus::Proposed && OtherRow->Proposed.TargetName == TEXT("kappa_dst"));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRigMapperMappingProposerConflictTest,
	"RigMapper.CrossRig.MappingProposerConflict",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperMappingProposerConflictTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::CrossRig::Tests::MappingProposer;

	// Two definitions disagree on where the same source goes, with equal strength.
	URigMapperDefinition* ToKappa = MakeGainDefinition(TEXT("RM_Test_ConflictKappa"), TEXT("alpha_src"), TEXT("kappa_dst"), 1.0);
	URigMapperDefinition* ToOmega = MakeGainDefinition(TEXT("RM_Test_ConflictOmega"), TEXT("alpha_src"), TEXT("omega_dst"), 1.0);

	const FRigMapperMappingProposer Proposer;
	const TArray<FString> Sources = { TEXT("alpha_src") };
	const TArray<FString> Targets = { TEXT("omega_dst"), TEXT("kappa_dst") };
	const FRigMapperMappingReview Review = Proposer.Propose(Sources, Targets, { ToKappa, ToOmega });
	const FRigMapperMappingReview Reversed = Proposer.Propose(Sources, Targets, { ToOmega, ToKappa });

	const FRigMapperProposalRow* Row = Review.FindRow(TEXT("alpha_src"));
	const FRigMapperProposalRow* ReversedRow = Reversed.FindRow(TEXT("alpha_src"));
	if (!TestNotNull(TEXT("The source has a row"), Row) || !TestNotNull(TEXT("The reversed run has a row"), ReversedRow))
	{
		return false;
	}
	TestTrue(TEXT("Disagreeing definitions are flagged"), Row->bConflictingEvidence);
	TestTrue(TEXT("Confidence is reduced by the conflict penalty"),
		FMath::IsNearlyEqual(Row->Proposed.Confidence, Proposer.GetConfig().ConflictPenalty, 1.0e-6));
	TestEqual(TEXT("A tie is broken by target name"), Row->Proposed.TargetName, FString(TEXT("kappa_dst")));
	if (TestEqual(TEXT("The other target is the alternative"), Row->Alternatives.Num(), 1))
	{
		TestEqual(TEXT("Alternative target"), Row->Alternatives[0].TargetName, FString(TEXT("omega_dst")));
	}
	TestEqual(TEXT("Definition order does not change the proposal"), ReversedRow->Proposed.TargetName, Row->Proposed.TargetName);
	TestEqual(TEXT("Definition order does not change the evidence"), ReversedRow->Proposed.DefinitionPaths, Row->Proposed.DefinitionPaths);

	// Existing-definition evidence outranks a name match for the same source.
	{
		const FRigMapperMappingReview NamedReview = Proposer.Propose({ TEXT("alpha_src") }, { TEXT("alpha_src"), TEXT("omega_dst") }, { ToOmega });
		if (const FRigMapperProposalRow* NamedRow = NamedReview.FindRow(TEXT("alpha_src")))
		{
			TestEqual(TEXT("The definition wins over an identical name"), NamedRow->Proposed.TargetName, FString(TEXT("omega_dst")));
			TestTrue(TEXT("Definition evidence"), NamedRow->Proposed.Evidence == ERigMapperProposalEvidence::ExistingDefinition);
		}
		else
		{
			AddError(TEXT("Expected a row for alpha_src"));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRigMapperMappingProposerSemanticTest,
	"RigMapper.CrossRig.MappingProposerSemantic",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperMappingProposerSemanticTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::CrossRig::Tests::MappingProposer;

	// No definitions at all: names are the only evidence. Names taken from the semantic matcher tests' vocabulary.
	const FRigMapperMappingProposer Proposer;
	const TArray<FString> Sources = { TEXT("jaw_open_pose"), TEXT("L_brow_up_pose"), TEXT("zzyzx") };
	const TArray<FString> Targets = { TEXT("jaw_open_pose"), TEXT("R_brow_up_pose") };
	const FRigMapperMappingReview Review = Proposer.Propose(Sources, Targets, TArray<URigMapperDefinition*>());

	TestEqual(TEXT("One row per source channel"), Review.Rows.Num(), Sources.Num());

	if (const FRigMapperProposalRow* Row = Review.FindRow(TEXT("jaw_open_pose")))
	{
		TestTrue(TEXT("Identical name is proposed"), Row->Status == ERigMapperProposalStatus::Proposed);
		TestEqual(TEXT("Identical name target"), Row->Proposed.TargetName, FString(TEXT("jaw_open_pose")));
		TestTrue(TEXT("Semantic evidence"), Row->Proposed.Evidence == ERigMapperProposalEvidence::Semantic);
		TestEqual(TEXT("Semantic source is 1"), Row->Proposed.SourceDelta, 1.0);
		TestEqual(TEXT("Semantic target is 1"), Row->Proposed.TargetDelta, 1.0);
		TestTrue(TEXT("No definitions cited"), Row->Proposed.DefinitionPaths.IsEmpty());
	}
	else
	{
		AddError(TEXT("Expected a row for jaw_open_pose"));
	}

	if (const FRigMapperProposalRow* Row = Review.FindRow(TEXT("L_brow_up_pose")))
	{
		TestTrue(TEXT("A mirrored-only match is rejected, not proposed"), Row->Status == ERigMapperProposalStatus::Rejected);
		if (TestEqual(TEXT("The refused pair is listed"), Row->Rejected.Num(), 1))
		{
			TestEqual(TEXT("Refused target"), Row->Rejected[0].TargetName, FString(TEXT("R_brow_up_pose")));
			TestFalse(TEXT("The refusal says why"), Row->Rejected[0].Summary.IsEmpty());
		}
		TestTrue(TEXT("Rejected sources are listed explicitly"), ContainsName(Review.RejectedSources, TEXT("L_brow_up_pose")));
	}
	else
	{
		AddError(TEXT("Expected a row for L_brow_up_pose"));
	}

	if (const FRigMapperProposalRow* Row = Review.FindRow(TEXT("zzyzx")))
	{
		TestTrue(TEXT("A name with nothing in common is unmatched"), Row->Status == ERigMapperProposalStatus::Unmatched);
	}
	else
	{
		AddError(TEXT("Expected a row for zzyzx"));
	}

	// Review order: proposed, then rejected, then unmatched.
	if (TestEqual(TEXT("Three rows"), Review.Rows.Num(), 3))
	{
		TestTrue(TEXT("Proposed first"), Review.Rows[0].Status == ERigMapperProposalStatus::Proposed);
		TestTrue(TEXT("Rejected second"), Review.Rows[1].Status == ERigMapperProposalStatus::Rejected);
		TestTrue(TEXT("Unmatched last"), Review.Rows[2].Status == ERigMapperProposalStatus::Unmatched);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRigMapperMappingProposerExamplesTest,
	"RigMapper.CrossRig.MappingProposerExamples",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperMappingProposerExamplesTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::CrossRig::Tests::MappingProposer;

	URigMapperDefinition* Direct = MakeGainDefinition(TEXT("RM_Test_ExampleDirect"), TEXT("alpha_src"), TEXT("omega_dst"), 0.5);
	URigMapperDefinition* Corrective = MakeCorrectiveDefinition(TEXT("RM_Test_ExampleCorrective"), TEXT("theta_src"), TEXT("iota_src"),
		TEXT("sigma_dst"));

	const TArray<FString> Sources = { TEXT("alpha_src"), TEXT("jaw_open_pose"), TEXT("theta_src"), TEXT("iota_src") };
	const TArray<FString> Targets = { TEXT("omega_dst"), TEXT("jaw_open_pose"), TEXT("sigma_dst") };
	const FRigMapperMappingProposer Proposer;
	FRigMapperMappingReview Review = Proposer.Propose(Sources, Targets, { Direct, Corrective });

	// Neutral away from zero, so "relative to neutral" is actually exercised.
	const double SourceNeutral = 0.25;
	const double TargetNeutral = 0.1;
	const FRigMapperAuthoringSide SourceSide = MakeSide(Sources, SourceNeutral);
	const FRigMapperAuthoringSide TargetSide = MakeSide(Targets, TargetNeutral);

	// Nothing ticked means nothing generated.
	TestEqual(TEXT("Nothing ticked generates nothing"), FRigMapperMappingProposer::MakeSessions(Review, SourceSide, TargetSide).Num(), 0);

	if (!TestEqual(TEXT("The corrective is proposed as a combination row"), Review.CombinationRows.Num(), 1))
	{
		return false;
	}
	const FRigMapperProposalRow& CombinationRow = Review.CombinationRows[0];
	TestEqual(TEXT("Combination target"), CombinationRow.Proposed.TargetName, FString(TEXT("sigma_dst")));
	TestEqual(TEXT("Combination sources"), CombinationRow.SourceNames, TArray<FString>({ TEXT("iota_src"), TEXT("theta_src") }));
	TestFalse(TEXT("Combination rows start unticked"), CombinationRow.bTicked);

	FRigMapperProposalRow* DirectRow = Review.FindRow(TEXT("alpha_src"));
	FRigMapperProposalRow* SemanticRow = Review.FindRow(TEXT("jaw_open_pose"));
	if (!TestNotNull(TEXT("Direct row"), DirectRow) || !TestNotNull(TEXT("Semantic row"), SemanticRow))
	{
		return false;
	}
	DirectRow->bTicked = true;
	SemanticRow->bTicked = true;
	Review.CombinationRows[0].bTicked = true;

	// A ticked row that is not proposed generates nothing.
	if (FRigMapperProposalRow* Unproposed = Review.Rows.FindByPredicate([](const FRigMapperProposalRow& InRow)
		{
			return InRow.Status != ERigMapperProposalStatus::Proposed;
		}))
	{
		Unproposed->bTicked = true;
	}

	const TArray<FRigMapperPoseAuthoringSession> Sessions = FRigMapperMappingProposer::MakeSessions(Review, SourceSide, TargetSide);
	if (!TestEqual(TEXT("One group per ticked, proposed row"), Sessions.Num(), 3))
	{
		return false;
	}

	TArray<FGuid> GroupIds;
	for (const FRigMapperPoseAuthoringSession& Session : Sessions)
	{
		TestFalse(TEXT("Each row is its own group"), GroupIds.Contains(Session.GroupId));
		GroupIds.Add(Session.GroupId);
		TestEqual(TEXT("One example per group"), Session.Examples.Num(), 1);
		TestEqual(TEXT("One replay per example"), Session.ExampleReplays.Num(), 1);

		// The generated group is ordinary: the normal Pose Pairs review accepts it as is.
		FRigMapperPoseMappingProposal Proposal;
		FString Error;
		const bool bBuilt = FRigMapperPoseMappingService::BuildProposal(Session, Proposal, Error);
		TestTrue(FString::Printf(TEXT("Group '%s' builds a mapping proposal: %s"), *Session.Label, *Error), bBuilt);
	}

	// Rows are generated in review order: direct row, semantic row, then the combination row.
	{
		const FRigMapperPosePair& Pair = Sessions[0].Examples[0];
		const FRigMapperPoseValue* Source = Pair.Source.FindValue(TEXT("alpha_src"));
		const FRigMapperPoseValue* Target = Pair.TargetReference.FindValue(TEXT("omega_dst"));
		TestTrue(TEXT("Direct row: independent rule"), Sessions[0].Rule == ERigMapperAuthoringRule::Independent);
		TestTrue(TEXT("Direct row: source is neutral + 1"), Source && FMath::IsNearlyEqual(Source->Value, SourceNeutral + 1.0, 1.0e-6));
		TestTrue(TEXT("Direct row: target takes the definition's response"),
			Target && FMath::IsNearlyEqual(Target->Value, TargetNeutral + 0.5, 1.0e-4));
	}
	{
		const FRigMapperPosePair& Pair = Sessions[1].Examples[0];
		const FRigMapperPoseValue* Source = Pair.Source.FindValue(TEXT("jaw_open_pose"));
		const FRigMapperPoseValue* Target = Pair.TargetReference.FindValue(TEXT("jaw_open_pose"));
		TestTrue(TEXT("Semantic row: source is neutral + 1"), Source && FMath::IsNearlyEqual(Source->Value, SourceNeutral + 1.0, 1.0e-6));
		TestTrue(TEXT("Semantic row: target is neutral + 1"), Target && FMath::IsNearlyEqual(Target->Value, TargetNeutral + 1.0, 1.0e-6));
		TestEqual(TEXT("Semantic row: only its own channels"), Pair.Source.Values.Num() + Pair.TargetReference.Values.Num(), 2);
	}
	{
		const FRigMapperPoseAuthoringSession& Session = Sessions[2];
		TestTrue(TEXT("Combination row: combined rule"), Session.Rule == ERigMapperAuthoringRule::CombinedExpression);
		TestEqual(TEXT("Combination row: both sources move"), Session.Examples[0].Source.Values.Num(), 2);
		const FRigMapperPoseValue* Target = Session.Examples[0].TargetReference.FindValue(TEXT("sigma_dst"));
		TestTrue(TEXT("Combination row: target takes the corrective's response"),
			Target && FMath::IsNearlyEqual(Target->Value, TargetNeutral + 1.0, 1.0e-4));
	}

	// A channel the side does not list is added with neutral 0 rather than dropped.
	{
		FRigMapperAuthoringSide EmptySource;
		FRigMapperAuthoringSide EmptyTarget;
		const TArray<FRigMapperPoseAuthoringSession> Bare = FRigMapperMappingProposer::MakeSessions(Review, EmptySource, EmptyTarget);
		if (TestEqual(TEXT("Same groups without side channels"), Bare.Num(), 3))
		{
			const FRigMapperPoseValue* Neutral = Bare[0].Source.Neutral.FindValue(TEXT("alpha_src"));
			TestTrue(TEXT("Missing neutral is added as 0"), Neutral && Neutral->Value == 0.0);
			FRigMapperPoseMappingProposal Proposal;
			FString Error;
			TestTrue(TEXT("A group built on empty sides still builds"), FRigMapperPoseMappingService::BuildProposal(Bare[0], Proposal, Error));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRigMapperMappingProposerAgreementTest,
	"RigMapper.CrossRig.MappingProposerAgreement",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperMappingProposerAgreementTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::CrossRig::Tests::MappingProposer;

	const FRigMapperMappingProposer Proposer;
	const FRigMapperMappingProposerConfig& Config = Proposer.GetConfig();

	// A chain that lands on another channel than the identical name: the name match is ranked first, the chain
	// stays as an alternative with reduced confidence.
	{
		URigMapperDefinition* First = MakeGainDefinition(TEXT("RM_Test_AgreeFirst"), TEXT("jaw_open_pose"), TEXT("beta_mid"), 1.0);
		URigMapperDefinition* Second = MakeGainDefinition(TEXT("RM_Test_AgreeSecond"), TEXT("beta_mid"), TEXT("omega_dst"), 1.0);
		const FRigMapperMappingReview Review = Proposer.Propose({ TEXT("jaw_open_pose") }, { TEXT("jaw_open_pose"), TEXT("omega_dst") },
			{ First, Second });
		const FRigMapperProposalRow* Row = Review.FindRow(TEXT("jaw_open_pose"));
		if (TestNotNull(TEXT("Contradiction: the source has a row"), Row)
			&& TestTrue(TEXT("Contradiction: the row is proposed"), Row->Status == ERigMapperProposalStatus::Proposed))
		{
			TestEqual(TEXT("The identical name wins over a contradicting chain"), Row->Proposed.TargetName, FString(TEXT("jaw_open_pose")));
			TestTrue(TEXT("Name evidence"), Row->Proposed.Evidence == ERigMapperProposalEvidence::Semantic);
			TestTrue(TEXT("The disagreement is flagged"), Row->bConflictingEvidence);
			if (TestTrue(TEXT("The chain is kept as an alternative"), Row->Alternatives.Num() >= 1))
			{
				const FRigMapperProposalCandidate& Chain = Row->Alternatives[0];
				TestEqual(TEXT("Chain target"), Chain.TargetName, FString(TEXT("omega_dst")));
				TestTrue(TEXT("Chain evidence"), Chain.Evidence == ERigMapperProposalEvidence::ChainedDefinitions);
				TestTrue(TEXT("The contradicted chain takes the conflict penalty"),
					FMath::IsNearlyEqual(Chain.Confidence, Config.HopPenalty * Config.ConflictPenalty, 1.0e-6));
			}
		}

		// With the strong-name rule off, the same evidence is ranked as before: chain first, name in the top three.
		FRigMapperMappingProposerConfig OffConfig;
		OffConfig.StrongSemanticScore = 2.0;
		const FRigMapperMappingReview OffReview = FRigMapperMappingProposer(OffConfig).Propose({ TEXT("jaw_open_pose") },
			{ TEXT("jaw_open_pose"), TEXT("omega_dst") }, { First, Second });
		if (const FRigMapperProposalRow* OffRow = OffReview.FindRow(TEXT("jaw_open_pose")))
		{
			TestEqual(TEXT("Rule off: the chain is proposed"), OffRow->Proposed.TargetName, FString(TEXT("omega_dst")));
			TestTrue(TEXT("Rule off: the disagreeing name is in the top three"),
				OffRow->Alternatives.Num() >= 1 && OffRow->Alternatives[0].TargetName == TEXT("jaw_open_pose"));
		}
		else
		{
			AddError(TEXT("Expected a row for jaw_open_pose with the rule off"));
		}
	}

	// A chain that reaches the source's namesake in the target rig: reachable (the namesake ends the chain, it is
	// not a cycle), and boosted by the agreeing name.
	{
		URigMapperDefinition* Out = MakeGainDefinition(TEXT("RM_Test_NamesakeOut"), TEXT("jaw_open_pose"), TEXT("beta_mid"), 1.0);
		URigMapperDefinition* Back = MakeGainDefinition(TEXT("RM_Test_NamesakeBack"), TEXT("beta_mid"), TEXT("jaw_open_pose"), 1.0);
		const FRigMapperMappingReview Review = Proposer.Propose({ TEXT("jaw_open_pose") }, { TEXT("jaw_open_pose") }, { Out, Back });
		const FRigMapperProposalRow* Row = Review.FindRow(TEXT("jaw_open_pose"));
		if (TestNotNull(TEXT("Namesake: the source has a row"), Row)
			&& TestTrue(TEXT("Namesake: the row is proposed"), Row->Status == ERigMapperProposalStatus::Proposed))
		{
			TestEqual(TEXT("The namesake is reached"), Row->Proposed.TargetName, FString(TEXT("jaw_open_pose")));
			TestTrue(TEXT("Through the chain"), Row->Proposed.Evidence == ERigMapperProposalEvidence::ChainedDefinitions);
			TestTrue(TEXT("Agreement lifts the chain above its hop penalty"), Row->Proposed.Confidence > Config.HopPenalty);
			TestFalse(TEXT("Agreement is not a conflict"), Row->bConflictingEvidence);
		}
	}

	// A partial name match (not strong enough to contradict) breaks the tie between two chains by agreement.
	{
		const FString Source = TEXT("alpha_beta_gamma_src");
		const FString Named = TEXT("alpha_beta_gamma_dst");
		FString Evidence;
		FString Reason;
		FRigMapperSemanticMatcher Matcher(Config.Semantic);
		const double NameScore = Matcher.ScorePair(Matcher.Tokenize(Source), Matcher.Tokenize(Named), Evidence, Reason);
		// Chain alone: omega 0.8, named 0.4. With the name: named 1 - (1 - 0.4) * (1 - NameScore), 0.85 at Dice 3/4.
		const double Expected = 1.0 - (1.0 - 0.5 * Config.HopPenalty) * (1.0 - NameScore);
		if (!TestTrue(TEXT("Fixture: a partial, accepted name match below the strong score that lifts the weaker chain past the other"),
			Reason.IsEmpty() && NameScore >= Config.Semantic.MinConfidence && NameScore < Config.StrongSemanticScore
			&& Expected > Config.HopPenalty))
		{
			return false;
		}

		URigMapperDefinition* First = MakeGainDefinition(TEXT("RM_Test_BoostFirst"), Source, TEXT("mid_curve"), 1.0);
		URigMapperDefinition* Split = MakeSplitDefinition(TEXT("RM_Test_BoostSplit"), TEXT("mid_curve"), TEXT("omega_dst"), 1.0, Named, 0.5);
		const FRigMapperMappingReview Review = Proposer.Propose({ Source }, { Named, TEXT("omega_dst") }, { First, Split });
		const FRigMapperProposalRow* Row = Review.FindRow(Source);
		if (TestNotNull(TEXT("Boost: the source has a row"), Row)
			&& TestTrue(TEXT("Boost: the row is proposed"), Row->Status == ERigMapperProposalStatus::Proposed))
		{
			TestEqual(TEXT("The agreeing chain is proposed"), Row->Proposed.TargetName, Named);
			TestTrue(TEXT("Still chain evidence"), Row->Proposed.Evidence == ERigMapperProposalEvidence::ChainedDefinitions);
			TestTrue(TEXT("Confidence is the noisy-OR of chain and name"), FMath::IsNearlyEqual(Row->Proposed.Confidence, Expected, 1.0e-4));
			if (TestTrue(TEXT("The other chain is an alternative"), Row->Alternatives.Num() >= 1))
			{
				TestEqual(TEXT("Other chain target"), Row->Alternatives[0].TargetName, FString(TEXT("omega_dst")));
				TestTrue(TEXT("Not contradicted: its confidence is unchanged"),
					FMath::IsNearlyEqual(Row->Alternatives[0].Confidence, Config.HopPenalty, 1.0e-6));
			}
		}
	}

	// Direct evidence nothing contradicts stays first, even over a partial name match to another target, and the
	// name match is offered in the top three.
	{
		URigMapperDefinition* Direct = MakeGainDefinition(TEXT("RM_Test_DirectFirst"), TEXT("alpha_beta_gamma_src"), TEXT("omega_dst"), 1.0);
		const FRigMapperMappingReview Review = Proposer.Propose({ TEXT("alpha_beta_gamma_src") },
			{ TEXT("alpha_beta_gamma_dst"), TEXT("omega_dst") }, { Direct });
		const FRigMapperProposalRow* Row = Review.FindRow(TEXT("alpha_beta_gamma_src"));
		if (TestNotNull(TEXT("Direct: the source has a row"), Row)
			&& TestTrue(TEXT("Direct: the row is proposed"), Row->Status == ERigMapperProposalStatus::Proposed))
		{
			TestEqual(TEXT("The direct target stays first"), Row->Proposed.TargetName, FString(TEXT("omega_dst")));
			TestTrue(TEXT("Direct evidence"), Row->Proposed.Evidence == ERigMapperProposalEvidence::ExistingDefinition);
			TestTrue(TEXT("Uncontradicted direct keeps full confidence"), FMath::IsNearlyEqual(Row->Proposed.Confidence, 1.0, 1.0e-6));
			TestFalse(TEXT("No conflict"), Row->bConflictingEvidence);
			TestTrue(TEXT("The disagreeing name match is in the top three"),
				Row->Alternatives.Num() >= 1 && Row->Alternatives[0].TargetName == TEXT("alpha_beta_gamma_dst"));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRigMapperMappingProposerRejectFloorTest,
	"RigMapper.CrossRig.MappingProposerRejectFloor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRigMapperMappingProposerRejectFloorTest::RunTest(const FString& Parameters)
{
	using namespace UE::RigMapper::CrossRig::Tests::MappingProposer;

	// Two equally strong two-hop chains disagree: 1.0 relative * HopPenalty * ConflictPenalty = 0.4, below the floor.
	URigMapperDefinition* ToBeta = MakeGainDefinition(TEXT("RM_Test_FloorToBeta"), TEXT("alpha_src"), TEXT("beta_mid"), 1.0);
	URigMapperDefinition* BetaToOmega = MakeGainDefinition(TEXT("RM_Test_FloorBetaOmega"), TEXT("beta_mid"), TEXT("omega_dst"), 1.0);
	URigMapperDefinition* ToGamma = MakeGainDefinition(TEXT("RM_Test_FloorToGamma"), TEXT("alpha_src"), TEXT("gamma_mid"), 1.0);
	URigMapperDefinition* GammaToKappa = MakeGainDefinition(TEXT("RM_Test_FloorGammaKappa"), TEXT("gamma_mid"), TEXT("kappa_dst"), 1.0);
	const TArray<URigMapperDefinition*> Definitions = { ToBeta, BetaToOmega, ToGamma, GammaToKappa };
	const TArray<FString> Sources = { TEXT("alpha_src") };
	const TArray<FString> Targets = { TEXT("omega_dst"), TEXT("kappa_dst") };

	const FRigMapperMappingProposer Proposer;
	const FRigMapperMappingProposerConfig& Config = Proposer.GetConfig();
	if (!TestTrue(TEXT("Fixture: the conflicting chain is below the default floor"),
		Config.HopPenalty * Config.ConflictPenalty < Config.RejectFloor))
	{
		return false;
	}

	FRigMapperMappingReview Review = Proposer.Propose(Sources, Targets, Definitions);
	FRigMapperProposalRow* Row = Review.FindRow(TEXT("alpha_src"));
	if (!TestNotNull(TEXT("The source has a row"), Row))
	{
		return false;
	}
	TestTrue(TEXT("A row below the floor is unmatched, not proposed"), Row->Status == ERigMapperProposalStatus::Unmatched);
	TestTrue(TEXT("It is listed as unmatched"), ContainsName(Review.UnmatchedSources, TEXT("alpha_src")));
	TestFalse(TEXT("The reason names the floor"), Row->Reason.IsEmpty());
	TestEqual(TEXT("The weak candidates stay visible as alternatives"), Row->Alternatives.Num(), 2);
	TestTrue(TEXT("Nothing is proposed"), Row->Proposed.TargetName.IsEmpty());

	// Ticking it anyway generates nothing.
	Row->bTicked = true;
	const FRigMapperAuthoringSide SourceSide = MakeSide(Sources, 0.0);
	const FRigMapperAuthoringSide TargetSide = MakeSide(Targets, 0.0);
	TestEqual(TEXT("A ticked row below the floor generates nothing"),
		FRigMapperMappingProposer::MakeSessions(Review, SourceSide, TargetSide).Num(), 0);

	// The floor is a config constant: lowered below the conflicting chain, the row is proposed again.
	FRigMapperMappingProposerConfig LowFloor;
	LowFloor.RejectFloor = 0.5 * Config.HopPenalty * Config.ConflictPenalty;
	const FRigMapperMappingReview LowReview = FRigMapperMappingProposer(LowFloor).Propose(Sources, Targets, Definitions);
	const FRigMapperProposalRow* LowRow = LowReview.FindRow(TEXT("alpha_src"));
	if (TestNotNull(TEXT("Low floor: the source has a row"), LowRow))
	{
		TestTrue(TEXT("Low floor: proposed"), LowRow->Status == ERigMapperProposalStatus::Proposed);
		TestTrue(TEXT("Low floor: flagged as conflicting"), LowRow->bConflictingEvidence);
		TestTrue(TEXT("Low floor: still nothing generated while unticked"),
			FRigMapperMappingProposer::MakeSessions(LowReview, SourceSide, TargetSide).IsEmpty());
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
