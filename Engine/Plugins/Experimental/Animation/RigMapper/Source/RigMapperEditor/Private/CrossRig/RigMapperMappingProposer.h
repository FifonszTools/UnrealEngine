// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "CrossRig/RigMapperCrossRigTypes.h"
#include "CrossRig/RigMapperPoseAuthoringTypes.h"
#include "CrossRig/RigMapperPreviewEvaluator.h"
#include "CrossRig/RigMapperSemanticMatcher.h"

class URigMapperDefinition;

/**
 * Where a proposed tie-in comes from. Declared strongest first; by default the review list ranks by this order.
 * The one exception is a chain contradicted by a strong name match, see FRigMapperMappingProposer.
 */
enum class ERigMapperProposalEvidence : uint8
{
	// One existing definition already maps the source curve to the target curve.
	ExistingDefinition,

	// Existing definitions chained through one or more intermediate rigs (for example FN -> CD -> MH).
	ChainedDefinitions,

	// Names only, through FRigMapperSemanticMatcher. Says nothing about strength or sign.
	Semantic
};

enum class ERigMapperProposalStatus : uint8
{
	Proposed,

	// Plausible pairs were found, but a rule refused every one (mirrored side, opposed direction).
	Rejected,

	// Nothing was found.
	Unmatched
};

/** One possible target for a review row, with the evidence behind it. */
struct FRigMapperProposalCandidate
{
	FString TargetName;

	ERigMapperProposalEvidence Evidence = ERigMapperProposalEvidence::Semantic;

	// Path names of the definitions applied, in order. Empty for semantic evidence.
	TArray<FString> DefinitionPaths;

	// Source offset from neutral the response was measured at. 1 for semantic evidence.
	double SourceDelta = 1.0;

	// Target offset from neutral at SourceDelta. 1 for semantic evidence: names carry no magnitude.
	double TargetDelta = 1.0;

	/**
	 * In [0,1]. The response share (definitions) or name score (semantic), raised when the other kind of evidence
	 * names the same target and lowered when it contradicts it. Rows rank by evidence tier first.
	 */
	double Confidence = 0.0;

	// Human-readable account for the review list. For a rejected candidate, why it was refused.
	FString Summary;

	int32 GetHopCount() const
	{
		return DefinitionPaths.Num();
	}
};

/** One review row. Every row starts unticked; only ticked, proposed rows generate examples. */
struct FRigMapperProposalRow
{
	// The driving source channels. One for a per-channel row; several for a combination (corrective) row.
	TArray<FString> SourceNames;

	ERigMapperProposalStatus Status = ERigMapperProposalStatus::Unmatched;

	// Meaningful only when Status is Proposed.
	FRigMapperProposalCandidate Proposed;

	// Runner-up targets, best first, never repeating Proposed.TargetName.
	TArray<FRigMapperProposalCandidate> Alternatives;

	// Pairs a rule refused, best first, with the reason in Summary.
	TArray<FRigMapperProposalCandidate> Rejected;

	// Existing definitions disagree on the target at the shortest chain length, or a strong name match disagrees
	// with them. Confidence is already reduced.
	bool bConflictingEvidence = false;

	bool bTicked = false;

	// Why the row is rejected or unmatched; empty for proposed rows. A row unmatched by the reject floor keeps its
	// candidates in Alternatives, so the artist can still see what was found.
	FString Reason;

	bool IsCombination() const
	{
		return SourceNames.Num() > 1;
	}

	const FString& GetSourceName() const
	{
		check(!SourceNames.IsEmpty());
		return SourceNames[0];
	}
};

/** The review list for one source/target rig pair. Data only; the Slate review list is built on top of it. */
struct FRigMapperMappingReview
{
	/**
	 * One row per source channel. Proposed rows first, ranked by evidence kind, chain length, confidence and
	 * source name; then rejected rows, then unmatched rows, each by source name.
	 */
	TArray<FRigMapperProposalRow> Rows;

	// Targets an existing definition drives from several sources at once (correctives), ordered by target name.
	TArray<FRigMapperProposalRow> CombinationRows;

	// Source channels of rejected and unmatched rows, in row order.
	TArray<FString> RejectedSources;
	TArray<FString> UnmatchedSources;

	// Case-sensitive lookup of a per-channel row.
	const FRigMapperProposalRow* FindRow(const FString& InSourceName) const;
	FRigMapperProposalRow* FindRow(const FString& InSourceName);
};

/** One output that moved when a definition was probed. */
struct FRigMapperProbeResponse
{
	FString Output;

	// Absolute output value under the probe.
	double Value = 0.0;

	// Value minus the output's value at neutral.
	double Delta = 0.0;
};

/** Case-sensitive FString map keys; see FRigMapperNameKeyFuncs for why a bare TMap<FString, ...> is not used. */
template <typename ValueType>
struct TRigMapperNameMapKeyFuncs : TDefaultMapKeyFuncs<FString, ValueType, false>
{
	static FORCEINLINE bool Matches(const FString& InA, const FString& InB)
	{
		return InA.Equals(InB, ESearchCase::CaseSensitive);
	}

	static FORCEINLINE uint32 GetKeyHash(const FString& InKey)
	{
		return FCrc::StrCrc32(*InKey);
	}
};

template <typename ValueType>
using TRigMapperNameMap = TMap<FString, ValueType, FDefaultSetAllocator, TRigMapperNameMapKeyFuncs<ValueType>>;

/**
 * Measures how one existing definition responds when some of its inputs move away from neutral.
 *
 * Neutral is every declared input at 0, the rest value of the curves these definitions read and write. Probing
 * runs the definition through FRigMapperPreviewEvaluator, so the response is what the runtime would produce,
 * including SDK keys, clamps and correctives, rather than a static reading of the feature graph.
 *
 * Holds a non-owning pointer: the caller keeps the definition alive while the probe is used.
 */
class FRigMapperDefinitionProbe
{
public:
	explicit FRigMapperDefinitionProbe(URigMapperDefinition* InDefinition);

	// False when the definition is null or does not compile.
	bool IsValid() const
	{
		return bValid;
	}

	URigMapperDefinition* GetDefinition() const
	{
		return Definition;
	}

	// The definition's declared inputs, case-sensitive.
	const FRigMapperNameSet& GetInputNames() const
	{
		return InputNames;
	}

	// The definition's Outputs keys, sorted case-sensitively.
	const TArray<FString>& GetOutputNames() const
	{
		return OutputNames;
	}

	/**
	 * Evaluates with the given inputs set to absolute values and every other input at neutral.
	 *
	 * @param InInputs			Inputs to move. Names the definition does not declare are ignored.
	 * @param InMinResponse		Outputs whose delta is at most this are omitted.
	 * @param OutResponses		Outputs that moved, in GetOutputNames order.
	 * @return False when the definition could not be evaluated.
	 */
	bool Probe(const TArray<TPair<FString, float>>& InInputs, double InMinResponse, TArray<FRigMapperProbeResponse>& OutResponses);

	// Probe with one input, cached by input name and value.
	bool ProbeSingle(const FString& InInput, float InValue, double InMinResponse, TArray<FRigMapperProbeResponse>& OutResponses);

	/**
	 * Declared inputs an output reaches through the feature graph, sorted case-sensitively.
	 * Static structure only, so an input whose weight is zero still counts.
	 */
	void GatherDrivers(const FString& InOutput, TArray<FString>& OutInputs) const;

private:
	void GatherDriversRecursive(const FString& InNode, TArray<FString>& InOutVisited, TArray<FString>& OutInputs, int32 InDepth) const;

	URigMapperDefinition* Definition = nullptr;
	FRigMapperPreviewEvaluator Evaluator;
	FRigMapperNameSet InputNames;
	TArray<FString> OutputNames;
	TMap<FName, float> NeutralInputs;
	TArray<TOptional<double>> NeutralOutputs;
	TRigMapperNameMap<TArray<FRigMapperProbeResponse>> SingleProbeCache;
	bool bValid = false;
};

struct FRigMapperMappingProposerConfig
{
	// Most definitions one chain may apply. 1 disables chaining.
	int32 MaxChainLength = 3;

	// Confidence multiplier per hop beyond the first.
	double HopPenalty = 0.8;

	// Runner-up targets kept per row.
	int32 MaxAlternatives = 3;

	// Smallest output change, in curve units, that counts as a response.
	double MinResponse = 1.0e-3;

	// Intermediate curves followed per hop, strongest first. Bounds the search on dense definitions.
	int32 MaxBranchesPerHop = 8;

	// Confidence multiplier when existing definitions disagree on the target, or when a strong name match
	// contradicts a definition-backed candidate.
	double ConflictPenalty = 0.5;

	/**
	 * A name match at least this strong contradicts definition-backed candidates for other targets: a contradicted
	 * chain ranks after the name match, a contradicted direct candidate keeps its rank, and both take ConflictPenalty.
	 * 0.9 sits above every Dice score with one surplus token on names of up to four tokens (at most 8/9) and below
	 * an identical canonical name (1.0), so in practice only same-name or alias-identical pairs contradict.
	 */
	double StrongSemanticScore = 0.9;

	/**
	 * Candidates below this final confidence are never proposed; a row with none above it is Unmatched. 0.5 is the
	 * semantic matcher's own acceptance threshold, applied to every kind of evidence: a row is proposed only when its
	 * evidence is at least as likely right as wrong.
	 */
	double RejectFloor = 0.5;

	// Propose combination rows for targets an existing definition drives from several sources at once.
	bool bProposeCombinations = true;

	// Combination rows are proposed only up to this many sources.
	int32 MaxCombinationSources = 4;

	// Used for channels no existing definition covers.
	FRigMapperSemanticMatcherConfig Semantic;
};

/**
 * FRigMapperMappingProposer
 *
 * Proposes a best-guess initial mapping between two rigs as a review list. Evidence, strongest first:
 *	1. existing definitions mapping a source curve to a target curve, directly or chained through
 *	   intermediate rigs (bounded depth, a definition is never applied twice in one chain, shortest chain first);
 *	2. name similarity through FRigMapperSemanticMatcher.
 *
 * Both kinds are gathered for every source and fused per target (agreement-aware ranking):
 *	- agreement: a definition-backed target the names also match gets 1 - (1 - definition) * (1 - name);
 *	- contradiction: when the best name match reaches StrongSemanticScore, every definition-backed candidate for
 *	  another, worse-named target takes ConflictPenalty; a contradicted chain also ranks after the name match;
 *	- review tiers: direct, then uncontradicted chains and the strong name match, then contradicted chains, then
 *	  other name matches; within a tier, shortest chain, then confidence, then target name;
 *	- the best name match is kept in the top three when it disagrees with the proposal;
 *	- candidates below RejectFloor are never proposed; a row with none above it is Unmatched.
 *
 * UI-independent and writes nothing: rows become ordinary Pose Pairs groups through MakeSessions, and those
 * reach the graph only through the normal review and commit of the Pose Pairs workflow.
 */
class FRigMapperMappingProposer
{
public:
	FRigMapperMappingProposer();
	explicit FRigMapperMappingProposer(const FRigMapperMappingProposerConfig& InConfig);

	const FRigMapperMappingProposerConfig& GetConfig() const
	{
		return Config;
	}

	/**
	 * @param InSourceChannels	Source rig channel names. Duplicates are ignored.
	 * @param InTargetChannels	Target rig channel names.
	 * @param InDefinitions		Existing definitions usable as evidence. Null and uncompilable ones are skipped.
	 * @return Deterministic for the same inputs, independent of the order of InDefinitions.
	 */
	FRigMapperMappingReview Propose(
		const TArray<FString>& InSourceChannels,
		const TArray<FString>& InTargetChannels,
		const TArray<URigMapperDefinition*>& InDefinitions) const;

	/**
	 * Converts ticked, proposed rows into ordinary Pose Pairs groups, one group with one example per row.
	 *
	 * A semantic row is 1:1 relative to neutral (source + 1, target + 1); a row backed by existing definitions
	 * takes their measured response. Neutral values come from the given sides; a channel the side does not
	 * list is added with neutral 0. Nothing ticked generates nothing.
	 *
	 * @param InSourceSide		Source rig settings, channels and neutral of the current Pose Pairs session.
	 * @param InTargetSide		Target counterpart.
	 */
	static TArray<FRigMapperPoseAuthoringSession> MakeSessions(
		const FRigMapperMappingReview& InReview,
		const FRigMapperAuthoringSide& InSourceSide,
		const FRigMapperAuthoringSide& InTargetSide);

private:
	FRigMapperMappingProposerConfig Config;
	FRigMapperSemanticMatcher Matcher;

	// Same as Matcher with opposed directions allowed; tells a rule rejection from a plain mismatch.
	FRigMapperSemanticMatcher RelaxedMatcher;
};

FString LexToString(ERigMapperProposalEvidence InEvidence);
FString LexToString(ERigMapperProposalStatus InStatus);
