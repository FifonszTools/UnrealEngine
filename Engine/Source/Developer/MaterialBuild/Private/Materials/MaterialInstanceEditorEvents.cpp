// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialInstanceEditorEvents.h"

#include "Materials/MaterialCachedDataAnalysis.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialInstanceEditorEvents)

#if WITH_EDITOR

void FMaterialInstanceEditorEvents::ValidateCachedExpressionData(FMaterialCachedExpressionData& CachedData)
{
	UE::MaterialBuild::ValidateMaterialCachedExpressionData(CachedData, GetOwner());
}

#endif // WITH_EDITOR
