// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionInterface.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"

#include "MaterialFunctionInterfaceEditorOnlyData.generated.h"

// Optional, so cooked games never load it, and it exists only in editor targets. It keeps its /Script/RenderAssets path,
// which saved and cooked packages name. Without MaterialBuild a function has no editor-only data object, and
// UMaterialFunctionInterface::GetEditorOnlyData() returns null.
#if WITH_EDITOR
/** Editor-only data of a material function, kept in an optional subobject named after its owner. */
UCLASS(Optional, MinimalAPI, ScriptPackage=RenderAssets)
class UMaterialFunctionInterfaceEditorOnlyData : public UObject
{
	GENERATED_BODY()
public:
	//~ Begin UObject Interface.
	virtual void Serialize(FArchive& Ar) override;
	//~ End UObject Interface.
};

/**
 * MaterialBuild part of UMaterialFunctionInterface: the pointer to its editor-only data object, which
 * FMaterialFunctionInterfaceEditorOnlyFunctions creates. RenderAssets reaches it through IMaterialEditorOnlyDataHost, other
 * modules through UMaterialFunctionInterface::GetEditorOnlyData().
 */
UPARTIAL(UMaterialFunctionInterface)
struct FMaterialFunctionInterfaceEditorOnly
{
	GENERATED_BODY()

#if WITH_EDITORONLY_DATA
	UPROPERTY()
	TObjectPtr<UMaterialFunctionInterfaceEditorOnlyData> EditorOnlyData;
#endif
};

/**
 * MaterialBuild functions of UMaterialFunctionInterface. A subclass whose editor-only data has a class of its own overrides the
 * virtuals in a partial of its class that derives from this one, which is constructed in place of this one.
 */
UPARTIAL(UMaterialFunctionInterface)
struct FMaterialFunctionInterfaceEditorOnlyFunctions
{
	GENERATED_BODY()

	virtual ~FMaterialFunctionInterfaceEditorOnlyFunctions();

	/**
	 * Creates the editor-only data object, named after the owner because saved packages refer to it by that name. Runs after the
	 * owner's whole PostInitProperties chain, so no PostInitProperties override of a function class can read the object.
	 */
	void PostInitProperties();

	/** The class of the editor-only data object that PostInitProperties creates. */
	virtual const UClass* GetEditorOnlyDataClass() const;
};

/** Gives material functions their UMaterialFunctionEditorOnlyData. */
UPARTIAL(UMaterialFunction)
struct FMaterialFunctionEditorOnlyFunctions : public FMaterialFunctionInterfaceEditorOnlyFunctions
{
	GENERATED_BODY()

	virtual const UClass* GetEditorOnlyDataClass() const override;
};
#endif // WITH_EDITOR
