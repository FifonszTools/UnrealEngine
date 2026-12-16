// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Graph/MovieGraphCollectionSource.h"
#include "Graph/MovieGraphRenderLayerSubsystem.h"

class UMovieGraphCollection;

/**
 * Holds the state shared while evaluating one or more collections in a world.
 *
 * Creates an evaluation for each available collection source and accumulates matches across collections
 * independently for each source. A modifier can apply changes to the accumulated matches, and the editor
 * can inspect them through VisitEditorMatches().
 *
 * Use this context for a single synchronous evaluation on the game thread. Do not retain it across frames
 * or world changes.
 */
class FMovieGraphCollectionEvaluationContext
{
public:
	/** Creates an empty context for the collection sources available in InWorld. */
	explicit MOVIERENDERPIPELINECORE_API FMovieGraphCollectionEvaluationContext(const UWorld* InWorld);

#if WITH_EDITOR
	/** Visits the accumulated matches for editor inspection. Each match view is valid only during its callback. */
	MOVIERENDERPIPELINECORE_API void VisitEditorMatches(FMovieGraphCollectionEditorMatchVisitor Visitor) const;
#endif

private:
	friend class UMovieGraphCollection;
	friend class UMovieGraphCollectionModifier;

	/** Applies the modifier once per source with matches and appends any undo operations to OutUndo in application order. */
	void ApplyModifier(UMovieGraphCollectionModifier& Modifier, TArray<TUniqueFunction<void()>>& OutUndo) const;

	/** World shared by all source evaluations in this context. */
	const UWorld* World;

#if WITH_EDITOR
	/** Actor and component matches for editor inspection when the actor source is unavailable. */
	TOptional<FMovieGraphEvaluationResult> LegacyActorMatches;
#endif

	/** Keeps each source's match IDs with the evaluation that assigned them. */
	struct FSourceState
	{
		/** Resolves queries and applies modifiers for this source. */
		TUniquePtr<IMovieGraphCollectionSourceEvaluation> Evaluation;

		/** Union of the source's matches across all collections evaluated so far. */
		TSet<FMovieGraphCollectionMatchId> Matches;
	};

	/** Sources participating in this evaluation, in modifier application order. */
	TArray<FSourceState> Sources;
};
