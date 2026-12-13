// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInterfaceEditorEvents.h"

#include "MaterialInstanceEditorEvents.generated.h"

#if WITH_EDITOR
/** The editor build steps of material instances: the check of their cached expression data before the cook saves it. */
UPARTIAL(UMaterialInstance)
struct FMaterialInstanceEditorEvents : public FMaterialInterfaceEditorEvents
{
	GENERATED_BODY()

	virtual void ValidateCachedExpressionData(FMaterialCachedExpressionData& CachedData) override;
};
#endif // WITH_EDITOR
