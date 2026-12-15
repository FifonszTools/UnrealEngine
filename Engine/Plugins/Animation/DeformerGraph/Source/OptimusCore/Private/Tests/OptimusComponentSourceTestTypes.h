// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Animation/MeshDeformer.h"
#include "Animation/MeshDeformerInstance.h"
#include "Components/MeshComponent.h"

#include "OptimusComponentSourceTestTypes.generated.h"

// Instance created by UOptimusTestPositionDeformer. It reports a position output and runs no work.
UCLASS(NotBlueprintable, HideDropdown, Transient)
class UOptimusTestPositionDeformerInstance : public UMeshDeformerInstance
{
	GENERATED_BODY()

public:
	virtual void AllocateResources() override
	{
	}

	virtual void ReleaseResources() override
	{
	}

	virtual void EnqueueWork(const FEnqueueWorkDesc& InDesc) override
	{
	}

	virtual EMeshDeformerOutputBuffer GetOutputBuffers() const override
	{
		return EMeshDeformerOutputBuffer::SkinnedMeshPosition;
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
};

// Deformer that gives a mesh object the vertex factory for deformed positions, so a test can write the position buffer itself.
UCLASS(NotBlueprintable, HideDropdown, Transient)
class UOptimusTestPositionDeformer : public UMeshDeformer
{
	GENERATED_BODY()

public:
	virtual UMeshDeformerInstanceSettings* CreateSettingsInstance(UMeshComponent* InMeshComponent) override
	{
		return nullptr;
	}

	virtual UMeshDeformerInstance* CreateInstance(UMeshComponent* InMeshComponent, UMeshDeformerInstanceSettings* InSettings) override
	{
		return NewObject<UOptimusTestPositionDeformerInstance>(InMeshComponent);
	}
};
