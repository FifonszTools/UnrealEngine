// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DebugVisLocationProcessor.h"
#include "MassDebuggerWorld.h"
#include "Mass/Debugger.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(DebugVisLocationProcessor)

#if WITH_MASSGAMEPLAY_DEBUG
#include "DrawDebugHelpers.h"
#include "Engine/World.h"
#include "MassDebuggerSubsystem.h"
#include "MassCommonFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/ExecutionContext.h"
#include "MassMovementFragments.h"

namespace UE::Mass::Debug
{
	bool bDebugDrawAllEntities = false;

	namespace
	{
		FAutoConsoleVariableRef AnonymousCVars[] = {
			{TEXT("mass.debug.DrawAllEntities"), bDebugDrawAllEntities
				, TEXT("When enabled will debug-draw debug shapes marking all entities that have a TransformFragment")
				, ECVF_Cheat},
		};
	}
}
#endif // WITH_MASSGAMEPLAY_DEBUG

//----------------------------------------------------------------------//
// UDebugVisLocationProcessor
//----------------------------------------------------------------------//
UDebugVisLocationProcessor::UDebugVisLocationProcessor()
#if WITH_MASSGAMEPLAY_DEBUG
	: EntityQuery(*this)
	, AllLocationEntitiesQuery(*this)
#endif // WITH_MASSGAMEPLAY_DEBUG
{
#if WITH_MASSGAMEPLAY_DEBUG
	ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::SyncWorldToMass);
	bRequiresGameThreadExecution = true; // due to UMassDebuggerSubsystem access
	QueryBasedPruning = EMassQueryBasedPruning::Never;
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
#else
	bAutoRegisterWithProcessingPhases = false;
#endif // WITH_MASSGAMEPLAY_DEBUG
}

#if WITH_MASSGAMEPLAY_DEBUG
void UDebugVisLocationProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FSimDebugVisFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddTagRequirement<FMassDebuggableTag>(EMassFragmentPresence::All);
#if WITH_EDITORONLY_DATA
	ProcessorRequirements.AddSubsystemRequirement<UMassDebuggerSubsystem>(EMassFragmentAccess::ReadWrite);
#endif // WITH_EDITORONLY_DATA

	AllLocationEntitiesQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
}

void UDebugVisLocationProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
#if WITH_EDITORONLY_DATA
	QUICK_SCOPE_CYCLE_COUNTER(DebugVisLocationProcessor_Run);

	if (UE::Mass::Debug::bDebugDrawAllEntities == false)
	{
		const UWorld* World = Context.GetWorld();
		if (World != nullptr
			&& !World->bIsTearingDown
			&& World->GetNetMode() != NM_DedicatedServer)
		{
			UMassDebuggerSubsystem& Debugger = Context.GetMutableSubsystemChecked<UMassDebuggerSubsystem>();
			if (Debugger.HasDebugVisTypes() && Debugger.GatherDebugVisTransforms(EntityQuery, Context))
			{
				// Defer through Context.Defer() so parallel phases never write to EntityManager.Defer() concurrently.
				Debugger.RequestDeferredDebugVisFlush(Context.Defer());
			}
		}
	}
#endif // WITH_EDITORONLY_DATA
#if ENABLE_DRAW_DEBUG
	if (UE::Mass::Debug::bDebugDrawAllEntities)
	{
		if (const UWorld* World = UE::Mass::Debug::GetDebugDrawWorld(Context))
		{
			AllLocationEntitiesQuery.ForEachEntityChunk(Context, [World](const FMassExecutionContext& ChunkContext)
				{
					const FColor ArchetypeColor = ChunkContext.DebugGetArchetypeColor();

					const FVector DebugDrawBoxExtent(20.);
					constexpr float ArrowLength = 30.f;
					constexpr float ArrowHeadLength = ArrowLength / 5.f;
					constexpr float ArrowSize = ArrowHeadLength * ArrowHeadLength;

					const TConstArrayView<FTransformFragment> LocationList = ChunkContext.GetFragmentView<FTransformFragment>();

					for (const FTransformFragment& LocationFragment : LocationList)
					{
						const FTransform& Transform = LocationFragment.GetTransform();
						const FVector Location = Transform.GetLocation();
						DrawDebugSolidBox(World, Location, DebugDrawBoxExtent, ArchetypeColor);
						if (!Transform.GetRotation().IsIdentity())
						{
							const FVector ArrowEnd = Location + Transform.GetUnitAxis(EAxis::X) * ArrowLength;
							DrawDebugDirectionalArrow(World, Location, ArrowEnd, ArrowSize, ArchetypeColor);
						}
					}
				});
		}
	}
#endif // ENABLE_DRAW_DEBUG
}
#endif // WITH_MASSGAMEPLAY_DEBUG

//----------------------------------------------------------------------//
//  UMassProcessor_UpdateDebugVis
//----------------------------------------------------------------------//
UMassProcessor_UpdateDebugVis::UMassProcessor_UpdateDebugVis()
#if WITH_MASSGAMEPLAY_DEBUG
	: EntityQuery(*this)
#endif // WITH_MASSGAMEPLAY_DEBUG
{
#if WITH_MASSGAMEPLAY_DEBUG
	ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::UpdateWorldFromMass);
	bRequiresGameThreadExecution = true; // due to UMassDebuggerSubsystem access
#else
	bAutoRegisterWithProcessingPhases = false;
#endif // WITH_MASSGAMEPLAY_DEBUG
}

#if WITH_MASSGAMEPLAY_DEBUG
void UMassProcessor_UpdateDebugVis::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) 
{
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FDataFragment_DebugVis>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FAgentRadiusFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddTagRequirement<FMassDebuggableTag>(EMassFragmentPresence::All);

	ProcessorRequirements.AddSubsystemRequirement<UMassDebuggerSubsystem>(EMassFragmentAccess::ReadWrite);
}

void UMassProcessor_UpdateDebugVis::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	QUICK_SCOPE_CYCLE_COUNTER(UMassProcessor_UpdateDebugVis_Run);

	UMassDebuggerSubsystem& Debugger = Context.GetMutableSubsystemChecked<UMassDebuggerSubsystem>();
	Debugger.ResetDebugShapes();

	EntityQuery.ForEachEntityChunk(Context, [&Debugger](FMassExecutionContext& Context)
		{
			const TConstArrayView<FTransformFragment> LocationList = Context.GetFragmentView<FTransformFragment>();
			const TArrayView<FDataFragment_DebugVis> DebugVisList = Context.GetMutableFragmentView<FDataFragment_DebugVis>();
			const TArrayView<FAgentRadiusFragment> RadiiList = Context.GetMutableFragmentView<FAgentRadiusFragment>();

			for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
			{
				Debugger.AddShape(DebugVisList[EntityIt].Shape, LocationList[EntityIt].GetTransform().GetLocation(), RadiiList[EntityIt].Radius);
			}
		});
}
#endif // WITH_MASSGAMEPLAY_DEBUG
