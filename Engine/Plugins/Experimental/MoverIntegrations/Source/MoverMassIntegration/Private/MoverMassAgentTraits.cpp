// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "MoverMassAgentTraits.h"
#include "DefaultMovementSet/NavMoverComponent.h"
#include "MassMovementFragments.h"
#include "MassEntityTemplate.h"
#include "MassEntityTemplateRegistry.h"
#include "MoverMassTranslators.h"
#include "Translators/MassTransformHeightAboveFeetFragment.h"
#include "GameFramework/Actor.h"
#include "VisualLogger/VisualLogger.h"
#include "Mass/EntityView.h"

namespace UE::Mass::Mover::Private
{
	template<typename T>
	T* AsComponent(UObject& Owner)
	{
		T* Component = nullptr;
		if (AActor* AsActor = Cast<AActor>(&Owner))
		{
			Component = AsActor->FindComponentByClass<T>();
		}
		else
		{
			Component = Cast<T>(&Owner);
		}

		UE_CVLOG_UELOGF(Component == nullptr, &Owner, LogMass, Error, "Trying to extract %ls from %ls failed"
					    , *T::StaticClass()->GetName(), *Owner.GetName());

		return Component;
	}
}


//----------------------------------------------------------------------//
//  UMoverMassAgentTrait
//----------------------------------------------------------------------//
void UMoverMassAgentTrait::BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const
{
	BuildContext.AddFragment<FNavMoverComponentWrapperFragment>();
	BuildContext.AddFragment<FMassVelocityFragment>();
	BuildContext.AddFragment<FTransformFragment>();
	
	// the initializer can run after this trait is destroyed
	BuildContext.GetMutableObjectFragmentInitializers().Add([bSyncTransform = bSyncTransform](UObject& Owner, FMassEntityView& EntityView, const EMassTranslationDirection CurrentDirection)
	{
		if (UNavMoverComponent* NavMoverComponent = UE::Mass::Mover::Private::AsComponent<UNavMoverComponent>(Owner))
		{
			FNavMoverComponentWrapperFragment& ComponentFragment = EntityView.GetFragmentData<FNavMoverComponentWrapperFragment>();
			ComponentFragment.Component = NavMoverComponent;

			FMassVelocityFragment& VelocityFragment = EntityView.GetFragmentData<FMassVelocityFragment>();

			// the entity is the authority
			if (CurrentDirection ==  EMassTranslationDirection::MassToActor)
			{
				NavMoverComponent->RequestDirectMove(VelocityFragment.Value, /*bForceMaxSpeed*/false);
			}
			// actor is the authority
			else
			{
				VelocityFragment.Value = NavMoverComponent->GetVelocityForNavMovement();
			}

			if (bSyncTransform)
			{
				FTransformFragment& TransformFragment = EntityView.GetFragmentData<FTransformFragment>();

				// the entity is the authority
				if (CurrentDirection ==  EMassTranslationDirection::MassToActor)
				{
					if (USceneComponent* UpdatedObjectAsSceneComponent = Cast<USceneComponent>(NavMoverComponent->GetUpdatedObject()))
					{
						// TODO: Mover also doesn't like setting transforms directly and may cause a warning about outside systems modifying the updated component
						UpdatedObjectAsSceneComponent->SetWorldTransform(TransformFragment.GetTransform());
					}
				}
				// actor is the authority
				else
				{
					if (const USceneComponent* UpdatedObjectAsSceneComponent = Cast<USceneComponent>(NavMoverComponent->GetUpdatedObject()))
					{
						TransformFragment.SetTransform(UpdatedObjectAsSceneComponent->GetComponentTransform());
					}
				}
			}
		}
	});

	if (EnumHasAnyFlags(SyncDirection, EMassTranslationDirection::ActorToMass) || BuildContext.IsInspectingData())
	{
		// UMassNavMoverToMassTranslator only runs with it, and with the tag, the feet it copies are the only location the entity gets.
		BuildContext.AddFragment<FMassDesiredMovementFragment>();
		BuildContext.AddTag<FMassFeetLocationSyncTag>();
		BuildContext.AddTranslator<UMassNavMoverToMassTranslator>();
	}

	if (EnumHasAnyFlags(SyncDirection, EMassTranslationDirection::MassToActor) || BuildContext.IsInspectingData())
	{
		BuildContext.AddTranslator<UMassToNavMoverTranslator>();
	}
}

//----------------------------------------------------------------------//
//  UMoverMassAgentOrientationSyncTrait
//----------------------------------------------------------------------//
void UMoverMassAgentOrientationSyncTrait::BuildTemplate(FMassEntityTemplateBuildContext& BuildContext, const UWorld& World) const
{
	BuildContext.RequireFragment<FNavMoverComponentWrapperFragment>();

	if (EnumHasAnyFlags(SyncDirection, EMassTranslationDirection::ActorToMass) 
		|| BuildContext.IsInspectingData())
	{
		BuildContext.AddTranslator<UMassNavMoverActorOrientationToMassTranslator>();
	}
	
	if (EnumHasAnyFlags(SyncDirection, EMassTranslationDirection::MassToActor)
		|| BuildContext.IsInspectingData())
	{
		BuildContext.AddTranslator<UMassOrientationToNavMoverActorOrientationTranslator>();
	}
}