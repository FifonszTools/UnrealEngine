// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "Misc/Guid.h"
#include "MaterialValueType.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#endif // WITH_EDITOR
#include "MaterialExpressionMaterialLayerOutput.generated.h"

struct FPropertyChangedEvent;

#if WITH_EDITOR
UCLASS(hidecategories=object, MinimalAPI, ScriptPackage=Engine)
class UMaterialExpressionMaterialLayerOutput : public UMaterialExpressionFunctionOutput
{
	GENERATED_UCLASS_BODY()
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override
	{
		return MCT_MaterialAttributes;
	}

	virtual bool CanUserDeleteExpression() const override
	{
		return false;
	}
};
#endif // WITH_EDITOR



