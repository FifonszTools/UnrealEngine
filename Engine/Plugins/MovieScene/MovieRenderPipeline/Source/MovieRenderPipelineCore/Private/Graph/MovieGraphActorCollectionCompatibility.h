// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Graph/MovieGraphCollectionSource.h"

struct FMovieGraphEvaluationResult;
namespace UE::MovieGraph::Private
{
	/** Transitional factory for the actor collection source. Remove it when actors are removed from the engine. */
	using FActorEvaluationFactory = TUniquePtr<IMovieGraphCollectionSourceEvaluation>(*)(const UWorld*);
	FActorEvaluationFactory& GetActorEvaluationFactory();
#if WITH_EDITOR
	void VisitActorMatches(const FMovieGraphEvaluationResult& Matches, FMovieGraphCollectionEditorMatchVisitor Visitor);
#endif
}
