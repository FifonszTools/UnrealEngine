// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PCGComponentBaseExecutionState.h"

class UPCGComponent;

/** Legacy component specialization: implicit inputs, the activation flag and runtime generation. */
class FPCGComponentExecutionState : public FPCGComponentBaseExecutionState
{
public:
	FPCGComponentExecutionState() = default;
	explicit FPCGComponentExecutionState(UPCGComponent* InComponent);

	virtual UPCGData* GetSelfData() const override;
	virtual bool IsActive() const override;
	virtual bool IsManagedByRuntimeGenSystem() const override;
	virtual const UPCGSchedulingPolicyBase* GetRuntimeGenSchedulingPolicy() const override;
	virtual const FPCGRuntimeGenerationRadii& GetGenerationRadii() const override;
	virtual double GetGenerationRadiusFromGrid(uint32 InGrid) const override;
	virtual double GetCleanupRadiusFromGrid(uint32 InGrid) const override;
	virtual IPCGGraphExecutionSource* CreateLocalSource(const FPCGGridDescriptor& GridDescriptor, const FIntVector& CellCoords) override;
	virtual void DestroyLocalSource(IPCGGraphExecutionSource* InLocalSource) override;

private:
	UPCGComponent* GetComponent() const;
};
