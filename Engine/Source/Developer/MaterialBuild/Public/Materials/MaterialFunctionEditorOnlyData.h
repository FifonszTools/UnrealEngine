// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialFunctionInterfaceEditorOnlyData.h"

#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionCollection.h"
#endif // WITH_EDITOR

#include "MaterialFunctionEditorOnlyData.generated.h"

class FObjectPreSaveContext;

// Optional, so cooked games never load it, and it exists only in editor targets.
#if WITH_EDITOR
/** Editor-only data of a UMaterialFunction: the expressions and comments of its graph. */
UCLASS(MinimalAPI, Optional, ScriptPackage=Engine)
class UMaterialFunctionEditorOnlyData : public UMaterialFunctionInterfaceEditorOnlyData
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FMaterialExpressionCollection ExpressionCollection;

	//~ Begin UObject Interface.
	virtual void PreSave(FObjectPreSaveContext ObjectSaveContext) override;
	//~ End UObject Interface.
};
#endif // WITH_EDITOR
