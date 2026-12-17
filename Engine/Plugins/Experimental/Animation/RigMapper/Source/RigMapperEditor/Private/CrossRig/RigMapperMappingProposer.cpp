// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CrossRig/RigMapperMappingProposer.h"

#include "RigMapperDefinition.h"
#include "RigMapperEditorLog.h"

namespace UE::RigMapper::MappingProposer
{
	static bool ContainsExact(const TArray<FString>& InNames, const FString& InName)
	{
		return InNames.ContainsByPredicate([&InName](const FString& InCandidate)
		{
			return InCandidate.Equals(InName, ESearchCase::CaseSensitive);
		});
	}

	static void AddUniqueExact(TArray<FString>& InOutNames, const FString& InName)
	{
		if (!ContainsExact(InOutNames, InName))
		{
			InOutNames.Add(InName);
		}
	}

	static bool IsNameLess(const FString& InA, const FString& InB)
	{
		return InA.Compare(InB, ESearchCase::CaseSensitive) < 0;
	}

	static FString JoinDefinitionNames(const TArray<FString>& InDefinitionPaths)
	{
		TArray<FString> Names;
		for (const FString& Path : InDefinitionPaths)
		{
			FString Name = Path;
			int32 DotIndex = INDEX_NONE;
			if (Path.FindLastChar(TEXT('.'), DotIndex))
			{
				Name = Path.RightChop(DotIndex + 1);
			}
			Names.Add(Name);
		}
		return FString::Join(Names, TEXT(" -> "));
	}

	/** Deterministic order of candidates for one row: shortest chain, then confidence, then target name, then path. */
	static bool IsCandidateBefore(const FRigMapperProposalCandidate& InA, const FRigMapperProposalCandidate& InB)
	{
		if (InA.Evidence != InB.Evidence)
		{
			return static_cast<uint8>(InA.Evidence) < static_cast<uint8>(InB.Evidence);
		}
		if (InA.GetHopCount() != InB.GetHopCount())
		{
			return InA.GetHopCount() < InB.GetHopCount();
		}
		if (InA.Confidence != InB.Confidence)
		{
			return InA.Confidence > InB.Confidence;
		}
		const int32 TargetOrder = InA.TargetName.Compare(InB.TargetName, ESearchCase::CaseSensitive);
		if (TargetOrder != 0)
		{
			return TargetOrder < 0;
		}
		// Equal responses either way round (a linear mapping): prefer the positive probe, it reads naturally.
		if (InA.SourceDelta != InB.SourceDelta)
		{
			return InA.SourceDelta > InB.SourceDelta;
		}
		return IsNameLess(FString::Join(InA.DefinitionPaths, TEXT("|")), FString::Join(InB.DefinitionPaths, TEXT("|")));
	}

	/** Review order: proposed rows by evidence and confidence, then rejected, then unmatched; source name breaks ties. */
	static bool IsRowBefore(const FRigMapperProposalRow& InA, const FRigMapperProposalRow& InB)
	{
		if (InA.Status != InB.Status)
		{
			return static_cast<uint8>(InA.Status) < static_cast<uint8>(InB.Status);
		}
		if (InA.Status == ERigMapperProposalStatus::Proposed)
		{
			if (InA.Proposed.Evidence != InB.Proposed.Evidence)
			{
				return static_cast<uint8>(InA.Proposed.Evidence) < static_cast<uint8>(InB.Proposed.Evidence);
			}
			if (InA.Proposed.GetHopCount() != InB.Proposed.GetHopCount())
			{
				return InA.Proposed.GetHopCount() < InB.Proposed.GetHopCount();
			}
			if (InA.Proposed.Confidence != InB.Proposed.Confidence)
			{
				return InA.Proposed.Confidence > InB.Proposed.Confidence;
			}
		}
		return IsNameLess(FString::Join(InA.SourceNames, TEXT("|")), FString::Join(InB.SourceNames, TEXT("|")));
	}

	static bool AreNamesEqualExact(const TArray<FString>& InA, const TArray<FString>& InB)
	{
		if (InA.Num() != InB.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < InA.Num(); ++Index)
		{
			if (!InA[Index].Equals(InB[Index], ESearchCase::CaseSensitive))
			{
				return false;
			}
		}
		return true;
	}

	/** A target scored by name for one source. */
	struct FScoredTarget
	{
		FString TargetName;
		double Score = 0.0;
		FString Summary;
	};

	static bool IsScoredBefore(const FScoredTarget& InA, const FScoredTarget& InB)
	{
		if (InA.Score != InB.Score)
		{
			return InA.Score > InB.Score;
		}
		return IsNameLess(InA.TargetName, InB.TargetName);
	}

	/** One partial chain during the search: the curve reached, its value and how it was reached. */
	struct FChainState
	{
		FString Curve;
		float Value = 0.0f;
		double Magnitude = 0.0;
		TArray<int32> Definitions;
		TArray<FString> Curves;
	};

	/** A definition-backed candidate before ranking, with the probe sign it was found with. */
	struct FRawCandidate
	{
		FRigMapperProposalCandidate Candidate;
		float ProbeValue = 1.0f;
	};

	/**
	 * Breadth-first search from one source curve through the definitions, for each probe sign.
	 *
	 * Bounded by MaxChainLength, cycle-safe (a chain never applies the same definition twice and never expands a
	 * curve it already passed through) and shortest-first: once a chain length reaches a target curve, longer chains
	 * are not searched for that probe sign.
	 *
	 * A target curve ends the chain and is never expanded, so reaching one cannot form a cycle; it is recorded even
	 * when it has the name of the source or of an intermediate curve. Rigs that share curve names (MetaHuman and its
	 * LODs, rigs built from the same control set) map a curve to its namesake, and refusing a visited name would
	 * make exactly that answer unreachable.
	 */
	static void FindDefinitionCandidates(
		const FString& InSource,
		const FRigMapperNameSet& InTargets,
		const TArray<TUniquePtr<FRigMapperDefinitionProbe>>& InProbes,
		const FRigMapperMappingProposerConfig& InConfig,
		TArray<FRawCandidate>& OutCandidates)
	{
		// Both signs, because rig controls such as "CTRL_L_brow_raiseIn.ty" drive different shapes either way.
		const float ProbeValues[] = { 1.0f, -1.0f };
		for (const float ProbeValue : ProbeValues)
		{
			TArray<FChainState> Frontier;
			FChainState& Start = Frontier.AddDefaulted_GetRef();
			Start.Curve = InSource;
			Start.Value = ProbeValue;
			Start.Magnitude = FMath::Abs(ProbeValue);
			Start.Curves.Add(InSource);

			bool bFound = false;
			for (int32 Hop = 1; Hop <= InConfig.MaxChainLength && !Frontier.IsEmpty() && !bFound; ++Hop)
			{
				TArray<FChainState> Next;
				for (const FChainState& State : Frontier)
				{
					for (int32 DefinitionIndex = 0; DefinitionIndex < InProbes.Num(); ++DefinitionIndex)
					{
						FRigMapperDefinitionProbe& Probe = *InProbes[DefinitionIndex];
						if (State.Definitions.Contains(DefinitionIndex) || !Probe.GetInputNames().Contains(State.Curve))
						{
							continue;
						}

						TArray<FRigMapperProbeResponse> Responses;
						if (!Probe.ProbeSingle(State.Curve, State.Value, InConfig.MinResponse, Responses))
						{
							continue;
						}

						for (const FRigMapperProbeResponse& Response : Responses)
						{
							const bool bIsTarget = InTargets.Contains(Response.Output);
							if (!bIsTarget && ContainsExact(State.Curves, Response.Output))
							{
								continue;
							}

							TArray<int32> Path = State.Definitions;
							Path.Add(DefinitionIndex);

							if (bIsTarget)
							{
								FRawCandidate& Raw = OutCandidates.AddDefaulted_GetRef();
								Raw.ProbeValue = ProbeValue;
								FRigMapperProposalCandidate& Candidate = Raw.Candidate;
								Candidate.TargetName = Response.Output;
								Candidate.Evidence = Path.Num() == 1
									? ERigMapperProposalEvidence::ExistingDefinition
									: ERigMapperProposalEvidence::ChainedDefinitions;
								for (const int32 PathIndex : Path)
								{
									Candidate.DefinitionPaths.Add(InProbes[PathIndex]->GetDefinition()->GetPathName());
								}
								Candidate.SourceDelta = ProbeValue;
								Candidate.TargetDelta = Response.Delta;
								// Raw strength for now; normalized per row once every candidate is known.
								Candidate.Confidence = FMath::Abs(Response.Delta);
								bFound = true;
							}
							else if (Hop < InConfig.MaxChainLength)
							{
								FChainState& NextState = Next.AddDefaulted_GetRef();
								NextState.Curve = Response.Output;
								NextState.Value = static_cast<float>(Response.Value);
								NextState.Magnitude = FMath::Abs(Response.Delta);
								NextState.Definitions = MoveTemp(Path);
								NextState.Curves = State.Curves;
								NextState.Curves.Add(Response.Output);
							}
						}
					}
				}

				Next.Sort([](const FChainState& InA, const FChainState& InB)
				{
					if (InA.Magnitude != InB.Magnitude)
					{
						return InA.Magnitude > InB.Magnitude;
					}
					const int32 CurveOrder = InA.Curve.Compare(InB.Curve, ESearchCase::CaseSensitive);
					if (CurveOrder != 0)
					{
						return CurveOrder < 0;
					}
					return InA.Definitions.Num() < InB.Definitions.Num();
				});
				if (Next.Num() > InConfig.MaxBranchesPerHop)
				{
					Next.SetNum(FMath::Max(InConfig.MaxBranchesPerHop, 0));
				}
				Frontier = MoveTemp(Next);
			}
		}
	}

	/**
	 * Turns raw definition candidates into ranked candidates: best candidate per target, confidence relative to
	 * the strongest response at the same chain length and penalized per hop.
	 *
	 * @return True when different chains of the shortest length point at different targets (conflict).
	 */
	static bool RankDefinitionCandidates(TArray<FRawCandidate>&& InRaw, const FRigMapperMappingProposerConfig& InConfig,
		TArray<FRigMapperProposalCandidate>& OutCandidates)
	{
		int32 MinHops = MAX_int32;
		for (const FRawCandidate& Raw : InRaw)
		{
			MinHops = FMath::Min(MinHops, Raw.Candidate.GetHopCount());
		}

		// Conflict: for one probe sign, each shortest chain's strongest target. More than one distinct target
		// means the existing definitions disagree. One definition driving several targets is not a conflict.
		TRigMapperNameMap<FRawCandidate> StrongestPerChain;
		for (const FRawCandidate& Raw : InRaw)
		{
			if (Raw.Candidate.GetHopCount() != MinHops)
			{
				continue;
			}
			const FString ChainKey = FString::Printf(TEXT("%s|%s"), Raw.ProbeValue > 0.0f ? TEXT("+") : TEXT("-"),
				*FString::Join(Raw.Candidate.DefinitionPaths, TEXT("|")));
			FRawCandidate* Existing = StrongestPerChain.Find(ChainKey);
			if (!Existing || Raw.Candidate.Confidence > Existing->Candidate.Confidence
				|| (Raw.Candidate.Confidence == Existing->Candidate.Confidence
					&& IsNameLess(Raw.Candidate.TargetName, Existing->Candidate.TargetName)))
			{
				StrongestPerChain.Add(ChainKey, Raw);
			}
		}
		TArray<FString> PositiveTargets;
		TArray<FString> NegativeTargets;
		for (const TPair<FString, FRawCandidate>& Pair : StrongestPerChain)
		{
			AddUniqueExact(Pair.Value.ProbeValue > 0.0f ? PositiveTargets : NegativeTargets, Pair.Value.Candidate.TargetName);
		}
		const bool bConflictingEvidence = PositiveTargets.Num() > 1 || NegativeTargets.Num() > 1;

		// Strongest response per chain length, so confidence says how much of the source's effect a target takes.
		TMap<int32, double> StrongestPerHop;
		for (const FRawCandidate& Raw : InRaw)
		{
			double& Strongest = StrongestPerHop.FindOrAdd(Raw.Candidate.GetHopCount());
			Strongest = FMath::Max(Strongest, Raw.Candidate.Confidence);
		}

		TArray<FRigMapperProposalCandidate> Candidates;
		for (FRawCandidate& Raw : InRaw)
		{
			FRigMapperProposalCandidate& Candidate = Raw.Candidate;
			const double Strongest = StrongestPerHop.FindChecked(Candidate.GetHopCount());
			double Confidence = Strongest > 0.0 ? Candidate.Confidence / Strongest : 0.0;
			Confidence *= FMath::Pow(InConfig.HopPenalty, static_cast<double>(Candidate.GetHopCount() - 1));
			if (bConflictingEvidence && Candidate.GetHopCount() == MinHops)
			{
				Confidence *= InConfig.ConflictPenalty;
			}
			Candidate.Confidence = FMath::Clamp(Confidence, 0.0, 1.0);
			Candidate.Summary = FString::Printf(TEXT("%s: source %.3f -> target %.3f (relative to neutral)%s."),
				*JoinDefinitionNames(Candidate.DefinitionPaths), Candidate.SourceDelta, Candidate.TargetDelta,
				bConflictingEvidence && Candidate.GetHopCount() == MinHops ? TEXT("; existing definitions disagree") : TEXT(""));
			Candidates.Add(MoveTemp(Candidate));
		}

		Candidates.Sort([](const FRigMapperProposalCandidate& InA, const FRigMapperProposalCandidate& InB)
		{
			return IsCandidateBefore(InA, InB);
		});

		TArray<FString> Seen;
		for (FRigMapperProposalCandidate& Candidate : Candidates)
		{
			if (ContainsExact(Seen, Candidate.TargetName))
			{
				continue;
			}
			Seen.Add(Candidate.TargetName);
			OutCandidates.Add(MoveTemp(Candidate));
		}
		return bConflictingEvidence;
	}

	/**
	 * Review tiers, best first. The default order is the evidence order (direct, chained, semantic); only a
	 * contradiction moves a candidate, and only a chain moves down.
	 */
	enum class ECandidateTier : uint8
	{
		// One existing definition. Contradicted or not: an artist authored this exact pair.
		Direct,

		// A chain nothing contradicts, or the strong name match that contradicts the chains.
		ChainedOrStrongName,

		// A chain that contradicts a strong name match.
		ContradictedChain,

		// Every other name match.
		Name
	};

	struct FRankedCandidate
	{
		FRigMapperProposalCandidate Candidate;
		ECandidateTier Tier = ECandidateTier::Name;
	};

	static bool IsRankedBefore(const FRankedCandidate& InA, const FRankedCandidate& InB)
	{
		if (InA.Tier != InB.Tier)
		{
			return static_cast<uint8>(InA.Tier) < static_cast<uint8>(InB.Tier);
		}
		return IsCandidateBefore(InA.Candidate, InB.Candidate);
	}

	static const FScoredTarget* FindScored(const TArray<FScoredTarget>& InScored, const FString& InTargetName)
	{
		return InScored.FindByPredicate([&InTargetName](const FScoredTarget& InCandidate)
		{
			return InCandidate.TargetName.Equals(InTargetName, ESearchCase::CaseSensitive);
		});
	}

	static FRigMapperProposalCandidate MakeSemanticCandidate(const FScoredTarget& InScored)
	{
		FRigMapperProposalCandidate Candidate;
		Candidate.TargetName = InScored.TargetName;
		Candidate.Evidence = ERigMapperProposalEvidence::Semantic;
		Candidate.Confidence = InScored.Score;
		Candidate.SourceDelta = 1.0;
		Candidate.TargetDelta = 1.0;
		Candidate.Summary = FString::Printf(TEXT("%s. 1:1 assumed: names carry no strength or sign."), *InScored.Summary);
		return Candidate;
	}

	/**
	 * Agreement-aware fusion of definition-backed candidates and name matches for one source, ranked.
	 *
	 * The two kinds are independent: definitions measure what artists authored, names are what the rigs are
	 * called. Agreement raises confidence by a noisy-OR (no constant: either piece alone could have been right).
	 * A strong name match for another target contradicts a definition candidate; the candidate takes the
	 * ConflictPenalty, and a contradicted chain ranks after the name match because a chain is several other
	 * artists' decisions composed through intermediate rigs, which the hop penalty alone does not discount
	 * enough when it lands on a sibling channel. A direct candidate keeps its rank.
	 *
	 * @param InSemantic			Accepted name matches, best first.
	 * @param InOutConflicting		Set when a contradiction was found.
	 */
	static void FuseCandidates(TArray<FRigMapperProposalCandidate>&& InDefinitionCandidates, const TArray<FScoredTarget>& InSemantic,
		const FRigMapperMappingProposerConfig& InConfig, bool& InOutConflicting, TArray<FRankedCandidate>& OutRanked)
	{
		const FScoredTarget* BestName = InSemantic.IsEmpty() ? nullptr : &InSemantic[0];
		const bool bStrongName = BestName && BestName->Score >= InConfig.StrongSemanticScore;

		bool bContradicted = false;
		for (FRigMapperProposalCandidate& Candidate : InDefinitionCandidates)
		{
			const FScoredTarget* Named = FindScored(InSemantic, Candidate.TargetName);
			const double NameScore = Named ? Named->Score : 0.0;
			const bool bDirect = Candidate.Evidence == ERigMapperProposalEvidence::ExistingDefinition;

			FRankedCandidate Ranked;
			if (bStrongName && NameScore < BestName->Score)
			{
				Candidate.Confidence *= InConfig.ConflictPenalty;
				Candidate.Summary += FString::Printf(TEXT(" Contradicts the name match '%s' (%.2f)."), *BestName->TargetName, BestName->Score);
				Ranked.Tier = bDirect ? ECandidateTier::Direct : ECandidateTier::ContradictedChain;
				bContradicted = true;
			}
			else
			{
				if (Named)
				{
					Candidate.Confidence = 1.0 - (1.0 - Candidate.Confidence) * (1.0 - NameScore);
					Candidate.Summary += FString::Printf(TEXT(" Names agree (%.2f)."), NameScore);
				}
				Ranked.Tier = bDirect ? ECandidateTier::Direct : ECandidateTier::ChainedOrStrongName;
			}
			Candidate.Confidence = FMath::Clamp(Candidate.Confidence, 0.0, 1.0);
			Ranked.Candidate = MoveTemp(Candidate);
			OutRanked.Add(MoveTemp(Ranked));
		}
		InOutConflicting |= bContradicted;

		// Name matches for targets no definition reaches. A target a definition reaches is already fused above.
		const int32 DefinitionCount = OutRanked.Num();
		for (const FScoredTarget& Scored : InSemantic)
		{
			bool bCovered = false;
			for (int32 Index = 0; Index < DefinitionCount; ++Index)
			{
				bCovered |= OutRanked[Index].Candidate.TargetName.Equals(Scored.TargetName, ESearchCase::CaseSensitive);
			}
			if (bCovered)
			{
				continue;
			}
			FRankedCandidate Ranked;
			Ranked.Candidate = MakeSemanticCandidate(Scored);
			const bool bIsStrongBest = bStrongName && &Scored == BestName;
			Ranked.Tier = bIsStrongBest ? ECandidateTier::ChainedOrStrongName : ECandidateTier::Name;
			if (bIsStrongBest && bContradicted)
			{
				Ranked.Candidate.Summary += TEXT(" Existing definitions point elsewhere; see the alternatives.");
			}
			OutRanked.Add(MoveTemp(Ranked));
		}

		OutRanked.Sort([](const FRankedCandidate& InA, const FRankedCandidate& InB)
		{
			return IsRankedBefore(InA, InB);
		});
	}

	/**
	 * Picks the proposal and alternatives from ranked candidates. The proposal is the best-ranked candidate at or
	 * above RejectFloor; the best name match is moved into the top three when it disagrees with the proposal.
	 *
	 * @return False when no candidate reaches the floor (the row is then Unmatched, candidates kept as alternatives).
	 */
	static bool SelectProposal(TArray<FRankedCandidate>&& InRanked, const FScoredTarget* InBestName,
		const FRigMapperMappingProposerConfig& InConfig, FRigMapperProposalRow& OutRow)
	{
		int32 ProposedIndex = INDEX_NONE;
		for (int32 Index = 0; Index < InRanked.Num(); ++Index)
		{
			if (InRanked[Index].Candidate.Confidence >= InConfig.RejectFloor)
			{
				ProposedIndex = Index;
				break;
			}
		}

		TArray<FRigMapperProposalCandidate> Others;
		for (int32 Index = 0; Index < InRanked.Num(); ++Index)
		{
			if (Index == ProposedIndex)
			{
				OutRow.Proposed = MoveTemp(InRanked[Index].Candidate);
				OutRow.Status = ERigMapperProposalStatus::Proposed;
			}
			else
			{
				Others.Add(MoveTemp(InRanked[Index].Candidate));
			}
		}

		// Top three is the proposal plus two alternatives, or three alternatives when nothing is proposed.
		if (InBestName)
		{
			const FString& BestTarget = InBestName->TargetName;
			const int32 NameIndex = Others.IndexOfByPredicate([&BestTarget](const FRigMapperProposalCandidate& InCandidate)
			{
				return InCandidate.TargetName.Equals(BestTarget, ESearchCase::CaseSensitive);
			});
			const int32 LastTopThreeSlot = ProposedIndex != INDEX_NONE ? 1 : 2;
			if (NameIndex > LastTopThreeSlot)
			{
				FRigMapperProposalCandidate NameCandidate = MoveTemp(Others[NameIndex]);
				Others.RemoveAt(NameIndex);
				Others.Insert(MoveTemp(NameCandidate), LastTopThreeSlot);
			}
		}

		for (int32 Index = 0; Index < Others.Num() && Index < InConfig.MaxAlternatives; ++Index)
		{
			OutRow.Alternatives.Add(MoveTemp(Others[Index]));
		}
		return ProposedIndex != INDEX_NONE;
	}

	static bool SharesAnyToken(const FRigMapperCurveTokens& InA, const FRigMapperCurveTokens& InB)
	{
		for (const FRigMapperCurveToken& TokenA : InA.Tokens)
		{
			for (const FRigMapperCurveToken& TokenB : InB.Tokens)
			{
				if (TokenA.Matches(TokenB))
				{
					return true;
				}
			}
		}
		return false;
	}

	static void AddSideChannel(FRigMapperAuthoringSide& InOutSide, const FString& InName, double InMixerWeight, double& OutNeutral)
	{
		FRigMapperAuthoringChannel* Channel = InOutSide.Channels.FindByPredicate([&InName](const FRigMapperAuthoringChannel& InChannel)
		{
			return InChannel.Name.Equals(InName, ESearchCase::CaseSensitive);
		});
		if (!Channel)
		{
			Channel = &InOutSide.Channels.AddDefaulted_GetRef();
			Channel->Name = InName;
		}
		Channel->MixerWeight = InMixerWeight;

		if (const FRigMapperPoseValue* Neutral = InOutSide.Neutral.FindValue(InName))
		{
			OutNeutral = Neutral->Value;
		}
		else
		{
			OutNeutral = Channel->NeutralValue;
			InOutSide.Neutral.SetValue(InName, OutNeutral);
		}
	}
}

const FRigMapperProposalRow* FRigMapperMappingReview::FindRow(const FString& InSourceName) const
{
	return Rows.FindByPredicate([&InSourceName](const FRigMapperProposalRow& InRow)
	{
		return InRow.SourceNames.Num() == 1 && InRow.SourceNames[0].Equals(InSourceName, ESearchCase::CaseSensitive);
	});
}

FRigMapperProposalRow* FRigMapperMappingReview::FindRow(const FString& InSourceName)
{
	return Rows.FindByPredicate([&InSourceName](const FRigMapperProposalRow& InRow)
	{
		return InRow.SourceNames.Num() == 1 && InRow.SourceNames[0].Equals(InSourceName, ESearchCase::CaseSensitive);
	});
}

FRigMapperDefinitionProbe::FRigMapperDefinitionProbe(URigMapperDefinition* InDefinition)
	: Definition(InDefinition)
{
	if (!Definition)
	{
		return;
	}

	for (const FString& Input : Definition->Inputs)
	{
		InputNames.Add(Input);
		NeutralInputs.Add(FName(*Input), 0.0f);
	}
	Definition->Outputs.GetKeys(OutputNames);
	OutputNames.Sort([](const FString& InA, const FString& InB)
	{
		return InA.Compare(InB, ESearchCase::CaseSensitive) < 0;
	});

	Evaluator.SetDefinition(Definition);
	TMap<FName, float> Outputs;
	if (!Evaluator.EvaluatePose(NeutralInputs, Outputs))
	{
		UE_LOGF(LogRigMapperEditor, Log, "Mapping proposer skips '%ls': the definition does not evaluate.", *Definition->GetPathName());
		return;
	}

	NeutralOutputs.SetNum(OutputNames.Num());
	for (int32 OutputIndex = 0; OutputIndex < OutputNames.Num(); ++OutputIndex)
	{
		if (const float* Value = Outputs.Find(FName(*OutputNames[OutputIndex])))
		{
			NeutralOutputs[OutputIndex] = static_cast<double>(*Value);
		}
	}
	bValid = true;
}

bool FRigMapperDefinitionProbe::Probe(const TArray<TPair<FString, float>>& InInputs, double InMinResponse,
	TArray<FRigMapperProbeResponse>& OutResponses)
{
	OutResponses.Reset();
	if (!bValid)
	{
		return false;
	}

	for (const TPair<FString, float>& Input : InInputs)
	{
		if (float* Value = NeutralInputs.Find(FName(*Input.Key)))
		{
			*Value = Input.Value;
		}
	}

	TMap<FName, float> Outputs;
	const bool bEvaluated = Evaluator.EvaluatePose(NeutralInputs, Outputs);

	// Restore neutral before anything else, so a failed evaluation cannot leak into the next probe.
	for (const TPair<FString, float>& Input : InInputs)
	{
		if (float* Value = NeutralInputs.Find(FName(*Input.Key)))
		{
			*Value = 0.0f;
		}
	}

	if (!bEvaluated)
	{
		return false;
	}

	for (int32 OutputIndex = 0; OutputIndex < OutputNames.Num(); ++OutputIndex)
	{
		const float* Value = Outputs.Find(FName(*OutputNames[OutputIndex]));
		if (!Value)
		{
			continue;
		}
		const double Neutral = NeutralOutputs[OutputIndex].IsSet() ? NeutralOutputs[OutputIndex].GetValue() : 0.0;
		const double Delta = static_cast<double>(*Value) - Neutral;
		if (FMath::Abs(Delta) > InMinResponse)
		{
			FRigMapperProbeResponse& Response = OutResponses.AddDefaulted_GetRef();
			Response.Output = OutputNames[OutputIndex];
			Response.Value = static_cast<double>(*Value);
			Response.Delta = Delta;
		}
	}
	return true;
}

bool FRigMapperDefinitionProbe::ProbeSingle(const FString& InInput, float InValue, double InMinResponse,
	TArray<FRigMapperProbeResponse>& OutResponses)
{
	// %.9g round-trips a float, so equal keys mean equal probes. The threshold is part of the key.
	const FString Key = FString::Printf(TEXT("%s|%.9g|%.9g"), *InInput, static_cast<double>(InValue), InMinResponse);
	if (const TArray<FRigMapperProbeResponse>* Cached = SingleProbeCache.Find(Key))
	{
		OutResponses = *Cached;
		return true;
	}

	TArray<TPair<FString, float>> Inputs;
	Inputs.Add(TPair<FString, float>(InInput, InValue));
	if (!Probe(Inputs, InMinResponse, OutResponses))
	{
		return false;
	}
	SingleProbeCache.Add(Key, OutResponses);
	return true;
}

void FRigMapperDefinitionProbe::GatherDrivers(const FString& InOutput, TArray<FString>& OutInputs) const
{
	OutInputs.Reset();
	if (!Definition)
	{
		return;
	}
	const FString* Node = Definition->Outputs.Find(InOutput);
	if (!Node || Node->IsEmpty())
	{
		return;
	}
	TArray<FString> Visited;
	GatherDriversRecursive(*Node, Visited, OutInputs, 0);
	OutInputs.Sort([](const FString& InA, const FString& InB)
	{
		return InA.Compare(InB, ESearchCase::CaseSensitive) < 0;
	});
}

void FRigMapperDefinitionProbe::GatherDriversRecursive(const FString& InNode, TArray<FString>& InOutVisited, TArray<FString>& OutInputs,
	int32 InDepth) const
{
	using namespace UE::RigMapper::MappingProposer;

	// Depth and visited guards: FindDependencyCycle rejects cycles at validation, but a probe must not rely on it.
	if (InNode.IsEmpty() || InDepth > 64)
	{
		return;
	}
	if (InputNames.Contains(InNode))
	{
		AddUniqueExact(OutInputs, InNode);
		return;
	}
	if (ContainsExact(InOutVisited, InNode))
	{
		return;
	}
	InOutVisited.Add(InNode);

	ERigMapperFeatureType FeatureType = ERigMapperFeatureType::Input;
	const FRigMapperFeature* Feature = Definition->Features.Find(InNode, FeatureType);
	if (!Feature)
	{
		return;
	}
	TArray<FString> FeatureInputs;
	Feature->GetInputs(FeatureInputs);
	for (const FString& FeatureInput : FeatureInputs)
	{
		GatherDriversRecursive(FeatureInput, InOutVisited, OutInputs, InDepth + 1);
	}
}

namespace UE::RigMapper::MappingProposer
{
	static FRigMapperSemanticMatcherConfig MakeRelaxedConfig(const FRigMapperSemanticMatcherConfig& InConfig)
	{
		FRigMapperSemanticMatcherConfig Relaxed = InConfig;
		Relaxed.bRejectOpposedDirections = false;
		return Relaxed;
	}
}

FRigMapperMappingProposer::FRigMapperMappingProposer()
	: FRigMapperMappingProposer(FRigMapperMappingProposerConfig())
{
}

FRigMapperMappingProposer::FRigMapperMappingProposer(const FRigMapperMappingProposerConfig& InConfig)
	: Config(InConfig)
	, Matcher(InConfig.Semantic)
	, RelaxedMatcher(UE::RigMapper::MappingProposer::MakeRelaxedConfig(InConfig.Semantic))
{
}

FRigMapperMappingReview FRigMapperMappingProposer::Propose(
	const TArray<FString>& InSourceChannels,
	const TArray<FString>& InTargetChannels,
	const TArray<URigMapperDefinition*>& InDefinitions) const
{
	using namespace UE::RigMapper::MappingProposer;

	FRigMapperMappingReview Review;

	TArray<FString> Sources;
	for (const FString& Source : InSourceChannels)
	{
		if (!Source.IsEmpty())
		{
			AddUniqueExact(Sources, Source);
		}
	}
	TArray<FString> Targets;
	for (const FString& Target : InTargetChannels)
	{
		if (!Target.IsEmpty())
		{
			AddUniqueExact(Targets, Target);
		}
	}
	Targets.Sort([](const FString& InA, const FString& InB)
	{
		return IsNameLess(InA, InB);
	});
	const FRigMapperNameSet SourceSet(Sources);
	const FRigMapperNameSet TargetSet(Targets);

	// Definitions sorted by path, so the result does not depend on the order the caller listed them in.
	TArray<URigMapperDefinition*> Definitions;
	for (URigMapperDefinition* Definition : InDefinitions)
	{
		if (Definition && !Definitions.Contains(Definition))
		{
			Definitions.Add(Definition);
		}
	}
	Definitions.Sort([](const URigMapperDefinition& InA, const URigMapperDefinition& InB)
	{
		return InA.GetPathName().Compare(InB.GetPathName(), ESearchCase::CaseSensitive) < 0;
	});

	TArray<TUniquePtr<FRigMapperDefinitionProbe>> Probes;
	for (URigMapperDefinition* Definition : Definitions)
	{
		TUniquePtr<FRigMapperDefinitionProbe> Probe = MakeUnique<FRigMapperDefinitionProbe>(Definition);
		if (Probe->IsValid())
		{
			Probes.Add(MoveTemp(Probe));
		}
	}

	// Tokenize once per name; semantic scoring is O(sources * targets).
	TArray<FRigMapperCurveTokens> TargetTokens;
	TargetTokens.Reserve(Targets.Num());
	for (const FString& Target : Targets)
	{
		TargetTokens.Add(Matcher.Tokenize(Target));
	}
	const double MinConfidence = Matcher.GetConfig().MinConfidence;

	for (const FString& Source : Sources)
	{
		FRigMapperProposalRow& Row = Review.Rows.AddDefaulted_GetRef();
		Row.SourceNames.Add(Source);

		// 1. Existing definitions, direct or chained.
		TArray<FRigMapperProposalCandidate> DefinitionCandidates;
		if (Config.MaxChainLength > 0)
		{
			TArray<FRawCandidate> RawCandidates;
			FindDefinitionCandidates(Source, TargetSet, Probes, Config, RawCandidates);
			if (!RawCandidates.IsEmpty())
			{
				Row.bConflictingEvidence = RankDefinitionCandidates(MoveTemp(RawCandidates), Config, DefinitionCandidates);
			}
		}

		// 2. Names, for every source: they confirm or contradict the definitions, and stand alone where none reach.
		TArray<FScoredTarget> Accepted;
		TArray<FScoredTarget> RuleRejected;
		const FRigMapperCurveTokens SourceTokens = Matcher.Tokenize(Source);
		for (int32 TargetIndex = 0; TargetIndex < TargetTokens.Num(); ++TargetIndex)
		{
			FString Evidence;
			FString RejectionReason;
			const double Score = Matcher.ScorePair(SourceTokens, TargetTokens[TargetIndex], Evidence, RejectionReason);
			if (RejectionReason.IsEmpty())
			{
				if (Score >= MinConfidence)
				{
					FScoredTarget& Scored = Accepted.AddDefaulted_GetRef();
					Scored.TargetName = Targets[TargetIndex];
					Scored.Score = Score;
					Scored.Summary = MoveTemp(Evidence);
				}
				continue;
			}
			if (!SharesAnyToken(SourceTokens, TargetTokens[TargetIndex]))
			{
				continue;
			}

			// A rule rejection, as opposed to a plain mismatch, is a pair that would have scored without the rule.
			FString RelaxedEvidence;
			FString RelaxedReason;
			double RelaxedScore = 0.0;
			if (!FRigMapperSemanticMatcher::AreSidesCompatible(SourceTokens.Side, TargetTokens[TargetIndex].Side))
			{
				FRigMapperCurveTokens SameSide = TargetTokens[TargetIndex];
				SameSide.Side = SourceTokens.Side;
				RelaxedScore = Matcher.ScorePair(SourceTokens, SameSide, RelaxedEvidence, RelaxedReason);
			}
			else
			{
				RelaxedScore = RelaxedMatcher.ScorePair(SourceTokens, TargetTokens[TargetIndex], RelaxedEvidence, RelaxedReason);
			}
			if (RelaxedReason.IsEmpty() && RelaxedScore >= MinConfidence)
			{
				FScoredTarget& Scored = RuleRejected.AddDefaulted_GetRef();
				Scored.TargetName = Targets[TargetIndex];
				Scored.Score = RelaxedScore;
				Scored.Summary = MoveTemp(RejectionReason);
			}
		}

		Accepted.Sort([](const FScoredTarget& InA, const FScoredTarget& InB)
		{
			return IsScoredBefore(InA, InB);
		});
		RuleRejected.Sort([](const FScoredTarget& InA, const FScoredTarget& InB)
		{
			return IsScoredBefore(InA, InB);
		});

		for (int32 Index = 0; Index < RuleRejected.Num() && Index < Config.MaxAlternatives; ++Index)
		{
			FRigMapperProposalCandidate& Candidate = Row.Rejected.AddDefaulted_GetRef();
			Candidate.TargetName = RuleRejected[Index].TargetName;
			Candidate.Evidence = ERigMapperProposalEvidence::Semantic;
			Candidate.Confidence = RuleRejected[Index].Score;
			Candidate.Summary = RuleRejected[Index].Summary;
		}

		// 3. Fuse, rank and apply the reject floor.
		TArray<FRankedCandidate> Ranked;
		FuseCandidates(MoveTemp(DefinitionCandidates), Accepted, Config, Row.bConflictingEvidence, Ranked);
		const bool bHasCandidates = !Ranked.IsEmpty();
		const FString BestTarget = bHasCandidates ? Ranked[0].Candidate.TargetName : FString();
		const double BestConfidence = bHasCandidates ? Ranked[0].Candidate.Confidence : 0.0;
		if (SelectProposal(MoveTemp(Ranked), Accepted.IsEmpty() ? nullptr : &Accepted[0], Config, Row))
		{
			continue;
		}

		if (bHasCandidates)
		{
			Row.Status = ERigMapperProposalStatus::Unmatched;
			Row.Reason = FString::Printf(TEXT("Every candidate is below the reject floor %.2f (best: '%s' at %.2f); listed as alternatives."),
				Config.RejectFloor, *BestTarget, BestConfidence);
		}
		else if (!Row.Rejected.IsEmpty())
		{
			Row.Status = ERigMapperProposalStatus::Rejected;
			Row.Reason = FString::Printf(TEXT("Every plausible target was refused by a rule: %s"), *Row.Rejected[0].Summary);
		}
		else
		{
			Row.Status = ERigMapperProposalStatus::Unmatched;
			Row.Reason = TEXT("No existing definition reaches a target channel and no target name is similar enough.");
		}
	}

	Review.Rows.StableSort([](const FRigMapperProposalRow& InA, const FRigMapperProposalRow& InB)
	{
		return IsRowBefore(InA, InB);
	});
	for (const FRigMapperProposalRow& Row : Review.Rows)
	{
		if (Row.Status == ERigMapperProposalStatus::Rejected)
		{
			Review.RejectedSources.Add(Row.GetSourceName());
		}
		else if (Row.Status == ERigMapperProposalStatus::Unmatched)
		{
			Review.UnmatchedSources.Add(Row.GetSourceName());
		}
	}

	// Combinations are proposed only where an existing definition already has them: names cannot reveal a corrective.
	if (Config.bProposeCombinations)
	{
		for (const TUniquePtr<FRigMapperDefinitionProbe>& ProbePtr : Probes)
		{
			FRigMapperDefinitionProbe& Probe = *ProbePtr;
			for (const FString& Output : Probe.GetOutputNames())
			{
				if (!TargetSet.Contains(Output))
				{
					continue;
				}
				TArray<FString> Drivers;
				Probe.GatherDrivers(Output, Drivers);
				if (Drivers.Num() < 2 || Drivers.Num() > Config.MaxCombinationSources)
				{
					continue;
				}
				bool bAllSources = true;
				for (const FString& Driver : Drivers)
				{
					bAllSources &= SourceSet.Contains(Driver);
				}
				if (!bAllSources)
				{
					continue;
				}
				const bool bDuplicate = Review.CombinationRows.ContainsByPredicate([&Output, &Drivers](const FRigMapperProposalRow& InRow)
				{
					return InRow.Proposed.TargetName.Equals(Output, ESearchCase::CaseSensitive) && AreNamesEqualExact(InRow.SourceNames, Drivers);
				});
				if (bDuplicate)
				{
					continue;
				}

				TArray<TPair<FString, float>> AllDrivers;
				for (const FString& Driver : Drivers)
				{
					AllDrivers.Add(TPair<FString, float>(Driver, 1.0f));
				}
				TArray<FRigMapperProbeResponse> Responses;
				if (!Probe.Probe(AllDrivers, Config.MinResponse, Responses))
				{
					continue;
				}
				const FRigMapperProbeResponse* Combined = Responses.FindByPredicate([&Output](const FRigMapperProbeResponse& InResponse)
				{
					return InResponse.Output.Equals(Output, ESearchCase::CaseSensitive);
				});
				if (!Combined)
				{
					continue;
				}

				// Additive responses are already covered by the per-channel rows; only a non-additive one is a corrective.
				double SumOfSingles = 0.0;
				for (const FString& Driver : Drivers)
				{
					TArray<FRigMapperProbeResponse> Single;
					if (Probe.ProbeSingle(Driver, 1.0f, Config.MinResponse, Single))
					{
						for (const FRigMapperProbeResponse& Response : Single)
						{
							if (Response.Output.Equals(Output, ESearchCase::CaseSensitive))
							{
								SumOfSingles += Response.Delta;
							}
						}
					}
				}
				if (FMath::Abs(Combined->Delta - SumOfSingles) <= 0.5 * FMath::Abs(Combined->Delta))
				{
					continue;
				}

				FRigMapperProposalRow& Row = Review.CombinationRows.AddDefaulted_GetRef();
				Row.SourceNames = Drivers;
				Row.Status = ERigMapperProposalStatus::Proposed;
				Row.Proposed.TargetName = Output;
				Row.Proposed.Evidence = ERigMapperProposalEvidence::ExistingDefinition;
				Row.Proposed.DefinitionPaths.Add(Probe.GetDefinition()->GetPathName());
				Row.Proposed.SourceDelta = 1.0;
				Row.Proposed.TargetDelta = Combined->Delta;
				Row.Proposed.Confidence = 1.0;
				Row.Proposed.Summary = FString::Printf(TEXT("%s: %s all %.3f -> target %.3f (relative to neutral); corrective."),
					*JoinDefinitionNames(Row.Proposed.DefinitionPaths), *FString::Join(Drivers, TEXT(" + ")), 1.0, Combined->Delta);
			}
		}
		Review.CombinationRows.StableSort([](const FRigMapperProposalRow& InA, const FRigMapperProposalRow& InB)
		{
			const int32 TargetOrder = InA.Proposed.TargetName.Compare(InB.Proposed.TargetName, ESearchCase::CaseSensitive);
			if (TargetOrder != 0)
			{
				return TargetOrder < 0;
			}
			return IsNameLess(FString::Join(InA.SourceNames, TEXT("|")), FString::Join(InB.SourceNames, TEXT("|")));
		});
	}

	return Review;
}

TArray<FRigMapperPoseAuthoringSession> FRigMapperMappingProposer::MakeSessions(
	const FRigMapperMappingReview& InReview,
	const FRigMapperAuthoringSide& InSourceSide,
	const FRigMapperAuthoringSide& InTargetSide)
{
	using namespace UE::RigMapper::MappingProposer;

	TArray<FRigMapperPoseAuthoringSession> Sessions;
	const TArray<const TArray<FRigMapperProposalRow>*> RowLists = { &InReview.Rows, &InReview.CombinationRows };
	for (const TArray<FRigMapperProposalRow>* RowList : RowLists)
	{
		for (const FRigMapperProposalRow& Row : *RowList)
		{
			if (!Row.bTicked || Row.Status != ERigMapperProposalStatus::Proposed || Row.SourceNames.IsEmpty()
				|| Row.Proposed.TargetName.IsEmpty())
			{
				continue;
			}

			// A new session gets its own GroupId, so each ticked row is its own mapping group.
			FRigMapperPoseAuthoringSession& Session = Sessions.AddDefaulted_GetRef();
			Session.Source = InSourceSide;
			Session.Target = InTargetSide;
			Session.Label = FString::Printf(TEXT("%s to %s"), *FString::Join(Row.SourceNames, TEXT(" + ")), *Row.Proposed.TargetName);

			// A combination row drives the target from the mean of its sources, so the example's response is
			// reached only when every source moves; Independent would need one example per source.
			const bool bCombination = Row.IsCombination();
			Session.Rule = bCombination ? ERigMapperAuthoringRule::CombinedExpression : ERigMapperAuthoringRule::Independent;
			const double MixerWeight = bCombination ? 1.0 / static_cast<double>(Row.SourceNames.Num()) : 1.0;

			FRigMapperPosePair& Pair = Session.Examples.AddDefaulted_GetRef();
			Pair.Label = Session.Label;
			Pair.CapturedAtUtc = FDateTime::UtcNow();

			FRigMapperAuthoringExampleReplay& Replay = Session.ExampleReplays.AddDefaulted_GetRef();
			Replay.Label = Pair.Label;
			Replay.SourceSettings = Session.Source.Settings;
			Replay.TargetSettings = Session.Target.Settings;

			for (const FString& Source : Row.SourceNames)
			{
				double Neutral = 0.0;
				AddSideChannel(Session.Source, Source, bCombination ? MixerWeight : 1.0, Neutral);
				Pair.Source.SetValue(Source, Neutral + Row.Proposed.SourceDelta);
			}
			double TargetNeutral = 0.0;
			AddSideChannel(Session.Target, Row.Proposed.TargetName, 1.0, TargetNeutral);
			Pair.TargetReference.SetValue(Row.Proposed.TargetName, TargetNeutral + Row.Proposed.TargetDelta);

			// The replay is the whole pose: neutral everywhere except the example's channels.
			Replay.SourcePose = Session.Source.Neutral;
			Replay.TargetPose = Session.Target.Neutral;
			for (const FRigMapperPoseValue& Value : Pair.Source.Values)
			{
				Replay.SourcePose.SetValue(Value.Name, Value.Value);
			}
			for (const FRigMapperPoseValue& Value : Pair.TargetReference.Values)
			{
				Replay.TargetPose.SetValue(Value.Name, Value.Value);
			}
		}
	}
	return Sessions;
}

FString LexToString(ERigMapperProposalEvidence InEvidence)
{
	switch (InEvidence)
	{
	case ERigMapperProposalEvidence::ExistingDefinition:
		return TEXT("ExistingDefinition");
	case ERigMapperProposalEvidence::ChainedDefinitions:
		return TEXT("ChainedDefinitions");
	case ERigMapperProposalEvidence::Semantic:
		return TEXT("Semantic");
	default:
		return TEXT("Unknown");
	}
}

FString LexToString(ERigMapperProposalStatus InStatus)
{
	switch (InStatus)
	{
	case ERigMapperProposalStatus::Proposed:
		return TEXT("Proposed");
	case ERigMapperProposalStatus::Rejected:
		return TEXT("Rejected");
	case ERigMapperProposalStatus::Unmatched:
		return TEXT("Unmatched");
	default:
		return TEXT("Unknown");
	}
}
