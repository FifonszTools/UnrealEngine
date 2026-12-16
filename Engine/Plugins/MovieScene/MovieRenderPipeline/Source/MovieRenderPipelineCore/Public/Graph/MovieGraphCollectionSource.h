// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "PrimitiveComponentId.h"
#include "Features/IModularFeature.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

class UMovieGraphCollectionModifier;
class UMovieGraphConditionGroupQueryBase;
class UWorld;

/**
 * Identifies one match within a single IMovieGraphCollectionSourceEvaluation.
 *
 * The source evaluation assigns the same ID to the same object across queries and collections.
 * Movie Graph combines sets of IDs and passes the result back to that evaluation, which resolves
 * each ID to its object when applying a modifier or describing matches to the editor.
 *
 * IDs are valid only for the lifetime of the evaluation that assigned them. Different evaluations
 * can use the same ID for unrelated objects.
 */
using FMovieGraphCollectionMatchId = int32;

#if WITH_EDITOR
struct FTypedElementHandle;

/**
 * Editor view of one collection match for viewport preview, Outliner selection and script inspection.
 * VisitEditorMatches() describes the final matches to the editor. Modifiers use the source's match IDs directly.
 *
 * The view and its primitive IDs are valid only during the visitor callback. Copy any values you need to keep.
 */
struct FMovieGraphCollectionEditorMatchView
{
	/** Display name for inspection, including matches with no backing UObject. */
	FString Name;

	/** Optional, non-owning reference to the object represented by this match. */
	UObject* Object = nullptr;

	/** Primitives to highlight or isolate in the viewport. May be empty for a match with nothing to draw. */
	TConstArrayView<FPrimitiveComponentId> PrimitiveIds;

	/** Optional callback that resolves Object to an Outliner element. By default the editor selects actors and component owners. */
	FTypedElementHandle (*GetSelectionElement)(UObject*) = nullptr;
};

using FMovieGraphCollectionEditorMatchVisitor = TFunctionRef<void(const FMovieGraphCollectionEditorMatchView&)>;
#endif

/** One source's view of a world for a synchronous collection evaluation on the game thread. */
class IMovieGraphCollectionSourceEvaluation
{
public:
	virtual ~IMovieGraphCollectionSourceEvaluation() = default;

#if WITH_EDITOR
	/** Resolve the final match IDs for editor inspection without changing the world. */
	virtual void VisitEditorMatches(const TSet<FMovieGraphCollectionMatchId>& Matches, FMovieGraphCollectionEditorMatchVisitor Visitor) const = 0;
#endif

	/**
	 * Add an ID to OutMatches for each object matched by this query, including any implicit descendants.
	 * Reuse the object's ID if a previous query matched it. Unsupported queries add nothing.
	 */
	virtual void EvaluateQuery(const UMovieGraphConditionGroupQueryBase& Query, TSet<FMovieGraphCollectionMatchId>& OutMatches) = 0;

	/**
	 * Resolve the final match IDs and apply the modifier to those objects. Return an undo operation that owns
	 * its saved state and can outlive this evaluation and the matched objects. An unsupported modifier or a
	 * no-op can return an empty function.
	 */
	virtual TUniqueFunction<void()> ApplyModifier(const UMovieGraphCollectionModifier& Modifier, const TSet<FMovieGraphCollectionMatchId>& Matches) = 0;
};

/** Register this modular feature to participate in native collection evaluation and modification. */
class IMovieGraphCollectionSource : public IModularFeature
{
public:
	virtual ~IMovieGraphCollectionSource() = default;
	static MOVIERENDERPIPELINECORE_API FName GetModularFeatureName();

	virtual TUniquePtr<IMovieGraphCollectionSourceEvaluation> CreateEvaluation(const UWorld* World) const = 0;
};
