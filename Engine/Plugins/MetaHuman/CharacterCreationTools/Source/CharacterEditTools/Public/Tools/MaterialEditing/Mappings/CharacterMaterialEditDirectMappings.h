// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Core
#include "Containers/Array.h"

// CoreUObject
#include "UObject/NameTypes.h"

// CharacterEditTools
#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"

#include "CharacterMaterialEditDirectMappings.generated.h"

/**
 * A 1:1 mapping entry: one source property writes one material parameter (Toggle/Scalar/Vector/Texture) on
 * TargetMaterialSlots. MaterialParameter is filtered per-element by a type customization (GetOptions can't, as
 * it resolves against the owning group, not the element); PropertyName needs only the schema, so it uses GetOptions.
 */
USTRUCT()
struct FCharacterMaterialEditDirectMapping
{
	GENERATED_BODY()

	/** The mesh slots this entry is applied to. */
	UPROPERTY(EditAnywhere, Category = "Mapping", meta = (TitleProperty = "{MeshName} | {MaterialSlotName}"))
	TArray<FCharacterMaterialMeshSlot> TargetMaterialSlots;

	/** A property on the config's property bag whose value drives this parameter. */
	UPROPERTY(EditAnywhere, Category = "Mapping", meta = (GetOptions = "GetPropertyOptions"))
	FName PropertyName;

	/** How the source property is written to the material parameter. */
	UPROPERTY(EditAnywhere, Category = "Mapping")
	ECharacterMaterialEditParameterType ParameterType = ECharacterMaterialEditParameterType::Scalar;

	/** The target material parameter, scoped to the parameters exposed by this entry's TargetMaterialSlots. */
	UPROPERTY(EditAnywhere, Category = "Mapping")
	FName MaterialParameter;
};

/** Holds the config's direct (1:1) mappings. */
UCLASS(EditInlineNew, DisplayName = "Direct Mappings")
class UCharacterMaterialEditDirectMappings : public UCharacterMaterialEditMapping
{
	GENERATED_BODY()

public:
	/** The direct mapping entries. */
	UPROPERTY(EditAnywhere, Category = "Mappings", meta = (TitleProperty = "{PropertyName} -> {MaterialParameter}"))
	TArray<FCharacterMaterialEditDirectMapping> DirectMappings;

	//~Begin UCharacterMaterialEditMapping interface
	virtual TArray<FName> GetMappedProperties() const override;
	virtual void GetWrittenParameters(TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const override;
	virtual void GatherWrites(const FCharacterMaterialEditApplyContext& InContext, TArray<FCharacterMaterialEditWrite>& OutWrites) const override;
	//~End UCharacterMaterialEditMapping interface
};
