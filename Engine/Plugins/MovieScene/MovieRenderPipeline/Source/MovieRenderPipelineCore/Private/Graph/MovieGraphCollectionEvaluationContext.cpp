// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Graph/MovieGraphCollectionEvaluationContext.h"

#include "Features/IModularFeatures.h"
#include "MovieGraphActorCollectionCompatibility.h"

FMovieGraphCollectionEvaluationContext::FMovieGraphCollectionEvaluationContext(const UWorld* InWorld)
	: World(InWorld)
{
	if (!World)
	{
		return;
	}
	if (const UE::MovieGraph::Private::FActorEvaluationFactory Factory = UE::MovieGraph::Private::GetActorEvaluationFactory())
	{
		Sources.Add({Factory(World), {}});
	}
#if WITH_EDITOR
	else
	{
		LegacyActorMatches.Emplace();
	}
#endif
	for (const IMovieGraphCollectionSource* Source : IModularFeatures::Get().GetModularFeatureImplementations<IMovieGraphCollectionSource>(IMovieGraphCollectionSource::GetModularFeatureName()))
	{
		if (TUniquePtr<IMovieGraphCollectionSourceEvaluation> Evaluation = Source->CreateEvaluation(World))
		{
			Sources.Add({MoveTemp(Evaluation), {}});
		}
	}
}

void FMovieGraphCollectionEvaluationContext::ApplyModifier(UMovieGraphCollectionModifier& Modifier, TArray<TUniqueFunction<void()>>& OutUndo) const
{
	for (const FSourceState& Source : Sources)
	{
		if (!Source.Matches.IsEmpty())
		{
			if (TUniqueFunction<void()> Undo = Source.Evaluation->ApplyModifier(Modifier, Source.Matches))
			{
				OutUndo.Add(MoveTemp(Undo));
			}
		}
	}
}

#if WITH_EDITOR
void FMovieGraphCollectionEvaluationContext::VisitEditorMatches(FMovieGraphCollectionEditorMatchVisitor Visitor) const
{
	if (LegacyActorMatches.IsSet())
	{
		UE::MovieGraph::Private::VisitActorMatches(*LegacyActorMatches, Visitor);
	}
	for (const FSourceState& Source : Sources)
	{
		Source.Evaluation->VisitEditorMatches(Source.Matches, Visitor);
	}
}
#endif
