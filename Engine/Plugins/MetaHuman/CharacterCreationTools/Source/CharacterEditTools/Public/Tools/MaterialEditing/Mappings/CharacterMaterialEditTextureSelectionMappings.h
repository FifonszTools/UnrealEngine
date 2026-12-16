// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"
#include "UObject/NameTypes.h"

#include "CharacterMaterialEditTextureSelectionMappings.generated.h"

class UTexture;

/** A named custom texture default, independent of the material parameters it will drive. */
USTRUCT(BlueprintType)
struct FCharacterMaterialEditCustomTexture
{
	GENERATED_BODY()

	/** Stable logical identifier used by the selection mapping's custom texture bindings. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Custom Texture")
	FName TextureName;

	/** Authored default copied with the selection state; a soft reference avoids loading unused textures. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Custom Texture")
	TSoftObjectPtr<UTexture> DefaultTexture;
};

/** Authored selection and custom texture defaults stored together as one property-bag value. */
USTRUCT(BlueprintType)
struct FCharacterMaterialEditTextureSelectionState
{
	GENERATED_BODY()

	/** Authored preset value; must match a mapping entry's PropertyValue. There is no automatic first-preset fallback. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Texture Selection", meta = (ClampMin = "0", UIMin = "0"))
	int32 Selection = 0;

	/** Allows custom texture defaults to be selected instead of a preset. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Texture Selection")
	bool bAllowCustomTextures = false;

	/** Selects the named custom texture defaults when custom textures are allowed. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Texture Selection")
	bool bUseCustomTextures = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Texture Selection", meta = (EditCondition = "bAllowCustomTextures", EditConditionHides, TitleProperty = "TextureName"))
	TArray<FCharacterMaterialEditCustomTexture> CustomTextures;
};

USTRUCT()
struct FCharacterMaterialTextureSelection
{
	GENERATED_BODY()

	/** Preset value this entry matches (the property named by the owning mapping's PropertyName). */
	UPROPERTY(EditAnywhere, Category = "Texture Selection", meta = (ClampMin = "0", UIMin = "0"))
	int32 PropertyValue = 0;

	/** Localizable label shown as this option's tooltip in the texture-selection picker. */
	UPROPERTY(EditAnywhere, Category = "Texture Selection")
	FText Label;

	/** Preview image shown for this option in the texture-selection picker. Not written to the material. */
	UPROPERTY(EditAnywhere, Category = "Texture Selection")
	TSoftObjectPtr<UTexture2D> Thumbnail;

	/** Textures applied when this entry is selected, index-aligned with the owning mapping's MaterialParameterNames. */
	UPROPERTY(EditAnywhere, Category = "Texture Selection")
	TArray<TSoftObjectPtr<UTexture2D>> MaterialParameterValues;
};

/** Config binding from a selection state's logical texture name to a material parameter. */
USTRUCT()
struct FCharacterMaterialCustomTextureBinding
{
	GENERATED_BODY()

	/** Index into the owning mapping's TargetMaterialSlots. INDEX_NONE applies to all slots; other invalid indices do not apply. Reordering slots changes indexed destinations. */
	UPROPERTY(EditAnywhere, Category = "Custom Texture Binding", meta = (DisplayName = "Target Material Slot"))
	int32 TargetMaterialSlotIndex = INDEX_NONE;

	UPROPERTY(EditAnywhere, Category = "Custom Texture Binding")
	FName TextureName;

	UPROPERTY(EditAnywhere, Category = "Custom Texture Binding")
	FName MaterialParameter;

	/** Optional scalar parameter set to 1 in custom mode and 0 in preset mode. None leaves scalars untouched. */
	UPROPERTY(EditAnywhere, Category = "Custom Texture Binding")
	FName CustomTextureSwitchParameter;
};

/**
 * A texture-selection entry: a typed state selects a preset matched by PropertyValue.
 * Custom mode uses the state's named textures through CustomTextureBindings.
 * Target slots supply the material parameter options during authoring.
 */
USTRUCT()
struct FCharacterMaterialEditTextureSelectionMapping
{
	GENERATED_BODY()

	/** The mesh slots this entry is applied to. */
	UPROPERTY(EditAnywhere, Category = "Texture Mapping", meta = (TitleProperty = "{MeshName} -> {MaterialSlotName}"))
	TArray<FCharacterMaterialMeshSlot> TargetMaterialSlots;

	/** Selection source: an FCharacterMaterialEditTextureSelectionState property. */
	UPROPERTY(EditAnywhere, Category = "Texture Mapping", meta = (GetOptions = "GetTextureSelectionPropertyOptions"))
	FName PropertyName;

	/** The texture material parameters written to, index-aligned with each selection's MaterialParameterValues. */
	UPROPERTY(EditAnywhere, Category = "Texture Mapping")
	TArray<FName> MaterialParameterNames;

	/** The selectable entries, each matched against the source property by its PropertyValue. */
	UPROPERTY(EditAnywhere, Category = "Texture Mapping", meta = (TitleProperty = "{PropertyValue} - {Label}"))
	TArray<FCharacterMaterialTextureSelection> TextureSelections;

	/**
	 * Named textures and optional scalar switches for custom mode.
	 * Bind each preset parameter on each target slot to override it; uncovered preset parameters inherit parent textures.
	 */
	UPROPERTY(EditAnywhere, Category = "Texture Mapping", meta = (TitleProperty = "{TextureName} -> {MaterialParameter}"))
	TArray<FCharacterMaterialCustomTextureBinding> CustomTextureBindings;
};

/** Holds the config's texture-selection mappings. */
UCLASS(EditInlineNew, DisplayName = "Texture Selection Mappings")
class UCharacterMaterialEditTextureSelectionMappings : public UCharacterMaterialEditMapping
{
	GENERATED_BODY()

public:
	/** The texture-selection mapping entries. */
	UPROPERTY(EditAnywhere, Category = "Mappings", meta = (TitleProperty = "PropertyName"))
	TArray<FCharacterMaterialEditTextureSelectionMapping> Mappings;

	//~Begin UCharacterMaterialEditMapping interface
	virtual TArray<FName> GetMappedProperties() const override;
	virtual void GetWrittenParameters(TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const override;
	virtual void GatherWrites(const FCharacterMaterialEditApplyContext& InContext, TArray<FCharacterMaterialEditWrite>& OutWrites) const override;
	//~End UCharacterMaterialEditMapping interface
};