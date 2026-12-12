// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/IMaterialEditorOnlyDataHost.h"

#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialFunctionEditorOnlyData.h"

#if WITH_EDITOR

namespace UE::Materials::Private
{

// Registers itself when MaterialBuild loads, before any module starts up, so materials and functions created after that get
// the classes below.
static struct FMaterialEditorOnlyDataHost final : IMaterialEditorOnlyDataHost
{
	FMaterialEditorOnlyDataHost()
	{
		SetMaterialEditorOnlyDataHost(this);
	}

	virtual const UClass* GetMaterialEditorOnlyDataClass() override
	{
		return UMaterialEditorOnlyData::StaticClass();
	}

	virtual UMaterialEditorOnlyData* CastToMaterialEditorOnlyData(UObject* Object) override
	{
		return CastChecked<UMaterialEditorOnlyData>(Object, ECastCheckedType::NullAllowed);
	}

	virtual void DeclareMaterialConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass) override
	{
		OutConstructClasses.Add(FTopLevelAssetPath(UMaterialEditorOnlyData::StaticClass()));
	}

	virtual const UClass* GetMaterialFunctionEditorOnlyDataClass() override
	{
		return UMaterialFunctionEditorOnlyData::StaticClass();
	}

	virtual UMaterialFunctionEditorOnlyData* CastToMaterialFunctionEditorOnlyData(UMaterialFunctionInterfaceEditorOnlyData* Object) override
	{
		return CastChecked<UMaterialFunctionEditorOnlyData>(Object);
	}

	virtual TConstArrayView<TObjectPtr<UMaterialExpression>> GetMaterialFunctionExpressions(const UMaterialFunctionEditorOnlyData& EditorOnlyData) override
	{
		return EditorOnlyData.ExpressionCollection.Expressions;
	}
} GMaterialEditorOnlyDataHost;

} // namespace UE::Materials::Private

#endif // WITH_EDITOR
