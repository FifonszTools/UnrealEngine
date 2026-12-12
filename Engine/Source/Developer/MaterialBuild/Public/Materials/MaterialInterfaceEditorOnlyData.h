// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInterface.h"
#include "StaticParameterSet.h"
#include "Templates/SharedPointer.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"

#include "MaterialInterfaceEditorOnlyData.generated.h"

#define UE_API MATERIALBUILD_API

struct FMaterialCachedExpressionEditorOnlyData;

// Optional, so cooked games never load them, and they exist only in editor targets. They keep their /Script/RenderAssets path,
// which saved and cooked packages name. Without MaterialBuild a material has no editor-only data object, and
// UMaterialInterface::GetEditorOnlyData() returns null.
#if WITH_EDITOR
/** Editor-only data of a material or material instance, kept in an optional subobject named after its owner. */
UCLASS(Optional, MinimalAPI, ScriptPackage=RenderAssets)
class UMaterialInterfaceEditorOnlyData : public UObject
{
	GENERATED_BODY()
public:
	UMaterialInterfaceEditorOnlyData();
	UMaterialInterfaceEditorOnlyData(FVTableHelper& Helper);
	virtual ~UMaterialInterfaceEditorOnlyData();

	//~ Begin UObject Interface.
	virtual void Serialize(FArchive& Ar) override;
	//~ End UObject Interface.

	TSharedPtr<FMaterialCachedExpressionEditorOnlyData> CachedExpressionData;

	/** Set if CachedExpressionData was loaded from disk, should typically be true when running with cooked data, and false in the editor */
	bool bLoadedCachedExpressionData = false;
};

/** Editor-only data of a material instance: the static parameters that only the editor and the cook read. */
UCLASS(MinimalAPI, Optional, ScriptPackage=RenderAssets)
class UMaterialInstanceEditorOnlyData : public UMaterialInterfaceEditorOnlyData
{
	GENERATED_BODY()
public:
	UPROPERTY()
	FStaticParameterSetEditorOnlyData StaticParameters;
};

/**
 * MaterialBuild part of UMaterialInterface: the pointer to its editor-only data object, which FMaterialInterfaceEditorOnlyFunctions
 * creates. RenderAssets reaches it through IMaterialEditorOnlyDataHost, other modules through UMaterialInterface::GetEditorOnlyData().
 */
UPARTIAL(UMaterialInterface)
struct FMaterialInterfaceEditorOnly
{
	GENERATED_BODY()

#if WITH_EDITORONLY_DATA
	UPROPERTY(VisibleAnywhere, Instanced, Category = Material, meta = (AllowEditInlineCustomization, ShowInnerProperties))
	TObjectPtr<UMaterialInterfaceEditorOnlyData> EditorOnlyData;
#endif
};

/**
 * MaterialBuild functions of UMaterialInterface. A subclass whose editor-only data has a class of its own overrides the virtuals
 * in a partial of its class that derives from this one, which is constructed in place of this one.
 */
UPARTIAL(UMaterialInterface)
struct FMaterialInterfaceEditorOnlyFunctions
{
	GENERATED_BODY()

	virtual ~FMaterialInterfaceEditorOnlyFunctions();

	/**
	 * Creates the editor-only data object, named after the owner because saved packages refer to it by that name. Runs after the
	 * owner's whole PostInitProperties chain, so no PostInitProperties override of a material class can read the object.
	 */
	void PostInitProperties();

	/** The class of the editor-only data object that PostInitProperties creates. */
	virtual const UClass* GetEditorOnlyDataClass() const;
};

/** Gives materials their UMaterialEditorOnlyData. */
UPARTIAL(UMaterial)
struct FMaterialEditorOnlyFunctions : public FMaterialInterfaceEditorOnlyFunctions
{
	GENERATED_BODY()

	virtual const UClass* GetEditorOnlyDataClass() const override;
};

/** Gives material instances their UMaterialInstanceEditorOnlyData, and reads its static parameters. */
UPARTIAL(UMaterialInstance)
struct FMaterialInstanceEditorOnlyFunctions : public FMaterialInterfaceEditorOnlyFunctions
{
	GENERATED_BODY()

	virtual const UClass* GetEditorOnlyDataClass() const override;

	/** The static parameters that only the editor and the cook read. Empty while the instance has no editor-only data. */
	UE_API const FStaticParameterSetEditorOnlyData& GetEditorOnlyStaticParameters() const;
};
#endif // WITH_EDITOR

#undef UE_API
