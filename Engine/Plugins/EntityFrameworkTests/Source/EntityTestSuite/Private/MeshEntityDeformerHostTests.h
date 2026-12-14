// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Animation/MeshDeformer.h"
#include "Animation/MeshDeformerInstance.h"
#include "Components/MeshComponent.h"
#include "UObject/ObjectPtr.h"

#include "MeshEntityDeformerHostTests.generated.h"

// Instance created by UMeshEntityDeformerHostTestDeformer. It records the calls of its host and runs no work.
UCLASS(NotBlueprintable, HideDropdown, Transient)
class UMeshEntityDeformerHostTestInstance : public UMeshDeformerInstance
{
	GENERATED_BODY()

public:
	virtual void AllocateResources() override
	{
		++NumAllocateResourcesCalls;
	}

	virtual void ReleaseResources() override
	{
		++NumReleaseResourcesCalls;
	}

	virtual void EnqueueWork(const FEnqueueWorkDesc& InDesc) override
	{
		++NumEnqueueWorkCalls;
	}

	virtual EMeshDeformerOutputBuffer GetOutputBuffers() const override
	{
		return EMeshDeformerOutputBuffer::None;
	}

	virtual UMeshDeformerInstance* GetInstanceForSourceDeformer() override
	{
		return this;
	}

#if WITH_EDITORONLY_DATA
	virtual bool RequestReadbackDeformerGeometry(TUniquePtr<FMeshDeformerGeometryReadbackRequest> InRequest) override
	{
		return false;
	}
#endif // WITH_EDITORONLY_DATA

	int32 NumAllocateResourcesCalls = 0;
	int32 NumReleaseResourcesCalls = 0;
	int32 NumEnqueueWorkCalls = 0;
};

// Deformer set as the default deformer of the test mesh. It creates a UMeshEntityDeformerHostTestInstance on any host and records it.
UCLASS(NotBlueprintable, HideDropdown, Transient)
class UMeshEntityDeformerHostTestDeformer : public UMeshDeformer
{
	GENERATED_BODY()

public:
	virtual UMeshDeformerInstanceSettings* CreateSettingsInstance(UMeshComponent* InMeshComponent) override
	{
		return nullptr;
	}

	virtual UMeshDeformerInstance* CreateInstance(UMeshComponent* InMeshComponent, UMeshDeformerInstanceSettings* InSettings) override
	{
		return CreateInstanceOnObject(InMeshComponent, InSettings);
	}

	virtual UMeshDeformerInstance* CreateInstanceOnObject(UObject* InHost, UMeshDeformerInstanceSettings* InSettings) override
	{
		++NumCreateInstanceCalls;
		LastHost = InHost;
		LastInstance = NewObject<UMeshEntityDeformerHostTestInstance>(InHost);
		return LastInstance;
	}

	int32 NumCreateInstanceCalls = 0;

	UPROPERTY()
	TObjectPtr<UObject> LastHost;

	UPROPERTY()
	TObjectPtr<UMeshEntityDeformerHostTestInstance> LastInstance;
};
