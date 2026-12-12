// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "UObject/ObjectPtr.h"
#include "UObject/TopLevelAssetPath.h"

#define UE_API RENDERASSETS_API

#if WITH_EDITORONLY_DATA

class UClass;
class UMaterialEditorOnlyData;
class UMaterialExpression;
class UMaterialFunctionEditorOnlyData;
class UMaterialFunctionInterfaceEditorOnlyData;
class UObject;

namespace UE::Materials
{

/**
 * The editor-only data classes of UMaterial and UMaterialFunction, which live in MaterialBuild, and the members of those classes
 * that RenderAssets reads.
 * MaterialBuild registers this host when it loads, in targets with WITH_EDITOR, where those classes exist. Without it, materials
 * and functions create the RenderAssets base classes, their typed GetEditorOnlyData() returns null and functions have no expressions.
 */
class IMaterialEditorOnlyDataHost
{
public:
	virtual const UClass* GetMaterialEditorOnlyDataClass() = 0;
	virtual UMaterialEditorOnlyData* CastToMaterialEditorOnlyData(UObject* Object) = 0;
	virtual void DeclareMaterialConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass) = 0;

	virtual const UClass* GetMaterialFunctionEditorOnlyDataClass() = 0;
	virtual UMaterialFunctionEditorOnlyData* CastToMaterialFunctionEditorOnlyData(UMaterialFunctionInterfaceEditorOnlyData* Object) = 0;
	virtual TConstArrayView<TObjectPtr<UMaterialExpression>> GetMaterialFunctionExpressions(const UMaterialFunctionEditorOnlyData& EditorOnlyData) = 0;

protected:
	~IMaterialEditorOnlyDataHost() = default;
};

UE_API void SetMaterialEditorOnlyDataHost(IMaterialEditorOnlyDataHost* Host);
UE_API IMaterialEditorOnlyDataHost& GetMaterialEditorOnlyDataHost();

} // namespace UE::Materials

#endif // WITH_EDITORONLY_DATA

#undef UE_API
