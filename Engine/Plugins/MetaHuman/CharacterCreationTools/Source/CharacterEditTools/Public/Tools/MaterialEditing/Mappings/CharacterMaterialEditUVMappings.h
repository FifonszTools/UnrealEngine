// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Core
#include "Containers/Array.h"
#include "Internationalization/Text.h"

// CoreUObject
#include "UObject/NameTypes.h"
#include "UObject/SoftObjectPtr.h"

// CharacterEditTools
#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"

#include "CharacterMaterialEditUVMappings.generated.h"

class UTexture2D;

/**
 * A UV mapping entry: two scalar properties (U/V) drive two scalar parameters plus a UI swatch texture (sampled
 * for display only, not written). ParameterU/V are filtered per-element by a type customization, like the direct mapping.
 */
USTRUCT()
struct FCharacterMaterialEditUVMapping
{
	GENERATED_BODY()

	/** The mesh slots this entry is applied to. */
	UPROPERTY(EditAnywhere, Category = "UV Mapping", meta = (TitleProperty = "{MeshName} -> {MaterialSlotName}"))
	TArray<FCharacterMaterialMeshSlot> TargetMaterialSlots;

	/** The source property feeding the U channel. Pairs with PropertyV to drive one logical UV control. */
	UPROPERTY(EditAnywhere, Category = "UV Mapping", meta = (GetOptions = "GetScalarPropertyOptions"))
	FName PropertyU;

	/** The source property feeding the V channel. Pairs with PropertyU to drive one logical UV control. */
	UPROPERTY(EditAnywhere, Category = "UV Mapping", meta = (GetOptions = "GetScalarPropertyOptions"))
	FName PropertyV;

	/** Localizable label shown as this UV control's row label in the picker UI. */
	UPROPERTY(EditAnywhere, Category = "UV Mapping")
	FText Label;

	/** Scalar material parameter that receives the U coordinate. */
	UPROPERTY(EditAnywhere, Category = "UV Mapping")
	FName ParameterU;

	/** Scalar material parameter that receives the V coordinate. */
	UPROPERTY(EditAnywhere, Category = "UV Mapping")
	FName ParameterV;

	/** Texture sampled at (U, V) for the picker's color swatch. Not applied to the material. */
	UPROPERTY(EditAnywhere, Category = "UV Mapping")
	TSoftObjectPtr<UTexture2D> ColorPickerTexture;
};

/** Holds the config's UV-based mappings. */
UCLASS(EditInlineNew, DisplayName = "UV Mappings")
class UCharacterMaterialEditUVMappings : public UCharacterMaterialEditMapping
{
	GENERATED_BODY()

public:
	/** The UV mapping entries. */
	UPROPERTY(EditAnywhere, Category = "Mappings", meta = (TitleProperty = "Label"))
	TArray<FCharacterMaterialEditUVMapping> Mappings;

	//~Begin UCharacterMaterialEditMapping interface
	virtual TArray<FName> GetMappedProperties() const override;
	virtual void GetWrittenParameters(TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const override;
	virtual void GatherWrites(const FCharacterMaterialEditApplyContext& InContext, TArray<FCharacterMaterialEditWrite>& OutWrites) const override;
	//~End UCharacterMaterialEditMapping interface
};