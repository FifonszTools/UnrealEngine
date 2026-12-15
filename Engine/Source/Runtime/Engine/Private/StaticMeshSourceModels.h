// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/StaticMesh.h"

#include "StaticMeshSourceModels.generated.h"

#if WITH_EDITOR

/**
 * The Blueprint and script functions of a static mesh that edit its source models. They are functions of UStaticMesh for Blueprint
 * and Python, under the same names, and call the UStaticMesh member of the same name, which StaticMeshSourceModels.cpp defines
 * with the other source model members.
 */
UPARTIAL(UStaticMesh)
struct FStaticMeshSourceModelFunctions
{
	GENERATED_BODY()

	UFUNCTION(BlueprintCallable, Category="StaticMesh")
	void SetNumSourceModels(int32 Num);
};

#endif // WITH_EDITOR
