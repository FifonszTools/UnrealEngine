// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PCGComponentExecutionState.h"

#include "PCGComponent.h"
#include "PCGSubsystem.h"
#include "RuntimeGen/PCGRuntimeGenScheduler.h"

FPCGComponentExecutionState::FPCGComponentExecutionState(UPCGComponent* InComponent)
	: FPCGComponentBaseExecutionState(InComponent)
{
}

UPCGComponent* FPCGComponentExecutionState::GetComponent() const
{
	// Only UPCGComponent instantiates this adapter.
	return static_cast<UPCGComponent*>(Component);
}

UPCGData* FPCGComponentExecutionState::GetSelfData() const
{
	return GetComponent()->GetActorPCGData();
}

bool FPCGComponentExecutionState::IsActive() const
{
	return GetComponent()->bActivated;
}

bool FPCGComponentExecutionState::IsManagedByRuntimeGenSystem() const
{
	return GetComponent()->IsManagedByRuntimeGenSystem();
}

const UPCGSchedulingPolicyBase* FPCGComponentExecutionState::GetRuntimeGenSchedulingPolicy() const
{
	return GetComponent()->GetRuntimeGenSchedulingPolicy();
}

const FPCGRuntimeGenerationRadii& FPCGComponentExecutionState::GetGenerationRadii() const
{
	return GetComponent()->GetGenerationRadii();
}

double FPCGComponentExecutionState::GetGenerationRadiusFromGrid(uint32 InGrid) const
{
	return GetComponent()->GetGenerationRadiusFromGrid(InGrid);
}

double FPCGComponentExecutionState::GetCleanupRadiusFromGrid(uint32 InGrid) const
{
	return GetComponent()->GetCleanupRadiusFromGrid(InGrid);
}

IPCGGraphExecutionSource* FPCGComponentExecutionState::CreateLocalSource(const FPCGGridDescriptor& GridDescriptor, const FIntVector& CellCoords)
{
	// A local component has no local sources of its own.
	if (!ensure(!IsLocalSource()))
	{
		return nullptr;
	}

	UPCGComponent* PCGComponent = GetComponent();

	// Only a component generated at runtime creates its local components on demand.
	if (!PCGComponent->IsManagedByRuntimeGenSystem())
	{
		return nullptr;
	}

	const UPCGSubsystem* Subsystem = UPCGSubsystem::GetInstance(GetWorld());
	FPCGRuntimeGenScheduler* Scheduler = Subsystem ? Subsystem->GetRuntimeGenScheduler() : nullptr;
	return Scheduler ? Scheduler->CreateLocalSourceOnPartitionActor(PCGComponent, GridDescriptor, CellCoords) : nullptr;
}

void FPCGComponentExecutionState::DestroyLocalSource(IPCGGraphExecutionSource* InLocalSource)
{
	if (!ensure(!IsLocalSource()))
	{
		return;
	}

	const UPCGSubsystem* Subsystem = UPCGSubsystem::GetInstance(GetWorld());
	if (FPCGRuntimeGenScheduler* Scheduler = Subsystem ? Subsystem->GetRuntimeGenScheduler() : nullptr)
	{
		Scheduler->DestroyLocalSourceOnPartitionActor(GetComponent(), InLocalSource);
	}
}
