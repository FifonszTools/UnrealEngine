// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MovieGraphActorCollectionCompatibility.h"

#if WITH_EDITOR
#include "Components/PrimitiveComponent.h"
#include "GameFramework/Actor.h"
#include "Graph/MovieGraphRenderLayerSubsystem.h"
#endif

namespace UE::MovieGraph::Private
{
	FActorEvaluationFactory& GetActorEvaluationFactory()
	{
		static FActorEvaluationFactory Factory = nullptr;
		return Factory;
	}
}

#if WITH_EDITOR
void UE::MovieGraph::Private::VisitActorMatches(const FMovieGraphEvaluationResult& Matches, FMovieGraphCollectionEditorMatchVisitor Visitor)
{
	TArray<FPrimitiveComponentId> Primitives;
	for (AActor* Actor : Matches.MatchingActors)
	{
		if (IsValid(Actor))
		{
			Primitives.Reset();
			TInlineComponentArray<UPrimitiveComponent*> Components(Actor, /*bIncludeFromChildActors=*/true);
			for (const UPrimitiveComponent* Component : Components)
			{
				Primitives.Add(Component->GetPrimitiveSceneId());
			}
			Visitor({Actor->GetActorNameOrLabel(), Actor, Primitives});
		}
	}
	for (UActorComponent* Component : Matches.MatchingComponents)
	{
		if (IsValid(Component))
		{
			Primitives.Reset();
			if (const UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component))
			{
				Primitives.Add(Primitive->GetPrimitiveSceneId());
			}
			Visitor({Component->GetName(), Component, Primitives});
		}
	}
}
#endif
