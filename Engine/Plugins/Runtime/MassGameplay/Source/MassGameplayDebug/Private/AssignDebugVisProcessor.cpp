// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssignDebugVisProcessor.h"

#if WITH_EDITORONLY_DATA
#include UE_INLINE_GENERATED_CPP_BY_NAME(AssignDebugVisProcessor)

#if WITH_MASSGAMEPLAY_DEBUG
#include "Engine/World.h"
#include "Mass/ArchetypeCompositionTypes.h"
#include "Mass/EntityFragments.h"
#include "Mass/ExecutionContext.h"
#include "MassDebuggerSubsystem.h"
#include "MassGameplayDebugTypes.h"
#endif // WITH_MASSGAMEPLAY_DEBUG

//----------------------------------------------------------------------//
// UAssignDebugVisProcessor
//----------------------------------------------------------------------//
UAssignDebugVisProcessor::UAssignDebugVisProcessor()
#if WITH_MASSGAMEPLAY_DEBUG
	: EntityQuery(*this)
#endif // WITH_MASSGAMEPLAY_DEBUG
{
	bAutoRegisterWithProcessingPhases = false;

#if WITH_MASSGAMEPLAY_DEBUG
	ObservedTypes.Add(FSimDebugVisFragment::StaticStruct());
	ObservedTypes.Add(FMassDebuggableTag::StaticStruct());
	ObservedOperations = EMassObservedOperationFlags::Add;
	ExecutionFlags = static_cast<uint8>(EProcessorExecutionFlags::AllWorldModes);
	bRequiresGameThreadExecution = true; // due to UMassDebuggerSubsystem
#else
	bAutoRegisterWithObserverRegistry = false;
#endif // WITH_MASSGAMEPLAY_DEBUG
}

#if WITH_MASSGAMEPLAY_DEBUG
void UAssignDebugVisProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FSimDebugVisFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddTagRequirement<FMassDebuggableTag>(EMassFragmentPresence::All);

	ProcessorRequirements.AddSubsystemRequirement<UMassDebuggerSubsystem>(EMassFragmentAccess::ReadWrite);
}

void UAssignDebugVisProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	QUICK_SCOPE_CYCLE_COUNTER(AssignDebugVisProcessor_Execute);

	const UWorld* World = Context.GetWorld();
	if (World == nullptr
		|| World->bIsTearingDown
		|| World->GetNetMode() == NM_DedicatedServer)
	{
		return;
	}

	UMassDebuggerSubsystem& Debugger = Context.GetMutableSubsystemChecked<UMassDebuggerSubsystem>();
	bool bMarkedDirty = false;
	EntityQuery.ForEachEntityChunk(Context, [&Debugger, &bMarkedDirty](FMassExecutionContext& InContext)
	{
		const TConstArrayView<FSimDebugVisFragment> DebugVisList = InContext.GetFragmentView<FSimDebugVisFragment>();
		for (const FSimDebugVisFragment& DebugVis : DebugVisList)
		{
			if (ensure(DebugVis.VisualType >= 0))
			{
				Debugger.MarkDebugVisTypeDirty(DebugVis.VisualType);
				bMarkedDirty = true;
			}
		}
	});

	if (bMarkedDirty)
	{
		Debugger.RequestDeferredDebugVisFlush(EntityManager);
	}
}
#endif // WITH_MASSGAMEPLAY_DEBUG

URemoveDebugVisProcessor::URemoveDebugVisProcessor()
#if WITH_MASSGAMEPLAY_DEBUG
	: EntityQuery(*this)
#endif // WITH_MASSGAMEPLAY_DEBUG
{
	bAutoRegisterWithProcessingPhases = false;

#if WITH_MASSGAMEPLAY_DEBUG
	ObservedTypes.Add(FSimDebugVisFragment::StaticStruct());
	ObservedTypes.Add(FMassDebuggableTag::StaticStruct());
	ObservedOperations = EMassObservedOperationFlags::Remove;
	ExecutionFlags = static_cast<uint8>(EProcessorExecutionFlags::AllWorldModes);
	bRequiresGameThreadExecution = true; // due to UMassDebuggerSubsystem
#else
	bAutoRegisterWithObserverRegistry = false;
#endif // WITH_MASSGAMEPLAY_DEBUG
}

#if WITH_MASSGAMEPLAY_DEBUG
void URemoveDebugVisProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FSimDebugVisFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddTagRequirement<FMassDebuggableTag>(EMassFragmentPresence::All);

	ProcessorRequirements.AddSubsystemRequirement<UMassDebuggerSubsystem>(EMassFragmentAccess::ReadWrite);
}

void URemoveDebugVisProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	QUICK_SCOPE_CYCLE_COUNTER(RemoveDebugVisProcessor_Execute);

	const UWorld* World = Context.GetWorld();
	if (World == nullptr || World->GetNetMode() == NM_DedicatedServer)
	{
		return;
	}

	UMassDebuggerSubsystem& Debugger = Context.GetMutableSubsystemChecked<UMassDebuggerSubsystem>();
	bool bMarkedDirty = false;
	EntityQuery.ForEachEntityChunk(Context, [&Debugger, &bMarkedDirty](FMassExecutionContext& InContext)
	{
		const TConstArrayView<FSimDebugVisFragment> DebugVisList = InContext.GetFragmentView<FSimDebugVisFragment>();
		for (const FSimDebugVisFragment& DebugVis : DebugVisList)
		{
			if (DebugVis.VisualType >= 0)
			{
				Debugger.MarkDebugVisTypeDirty(DebugVis.VisualType);
				bMarkedDirty = true;
			}
		}
	});

	if (bMarkedDirty)
	{
		Debugger.RequestDeferredDebugVisFlush(EntityManager);
	}
}
#endif // WITH_MASSGAMEPLAY_DEBUG

#endif // WITH_EDITORONLY_DATA
