// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialFunctionEditorOnlyData.h"

#include "RenderAssetsLogs.h"
#include "UObject/ObjectSaveContext.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialFunctionEditorOnlyData)

#if WITH_EDITOR
void UMaterialFunctionEditorOnlyData::PreSave(FObjectPreSaveContext ObjectSaveContext)
{
	// If the collection of expressions got some null expressions remove them now, but warn the user about it.
	if (ExpressionCollection.Expressions.Remove(nullptr))
	{
		UE_LOGF(LogMaterial, Warning, "Material Function %ls editor only data contained null expression and some expressions may be missing. "
			"Please close and reopen this Material Function and verify it is still valid.",
			*GetFullName());
	}

	UMaterialFunctionInterfaceEditorOnlyData::PreSave(ObjectSaveContext);
}
#endif // WITH_EDITOR
