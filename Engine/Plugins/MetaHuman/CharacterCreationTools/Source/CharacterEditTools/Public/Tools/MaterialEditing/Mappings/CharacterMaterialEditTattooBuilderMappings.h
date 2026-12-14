// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"
#include "Tools/TattooBuilder/CharacterTattooBuilderConfig.h"
#include "UObject/NameTypes.h"
#include "CharacterMaterialEditTattooBuilderMappings.generated.h"

#define UE_API CHARACTEREDITTOOLS_API

class UCharacterMaterialEditConfigSet;
struct FCharacterTattooBuilderAppearanceSettings;

/** Where one tattoo builder surface's maps go: texture parameters on the materials of its slots, and the parameters set with them. */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderSurfaceBinding
{
	GENERATED_BODY()

	/** The surface whose maps go to the slots, a surface of the tattoo builder config of the entry's appearances. */
	UPROPERTY(EditAnywhere, Category = "Tattoo Builder", meta = (GetOptions = "GetSurfaceOptions"))
	FName Surface;

	/** The mesh slots that receive the surface's maps. */
	UPROPERTY(EditAnywhere, Category = "Tattoo Builder", meta = (TitleProperty = "{MeshName} -> {MaterialSlotName}"))
	TArray<FCharacterMaterialMeshSlot> TargetMaterialSlots;

	/** The parameters the maps are written to on those slots' materials. */
	UPROPERTY(EditAnywhere, Category = "Tattoo Builder", meta = (ShowOnlyInnerProperties))
	FCharacterTattooBuilderMaterialBinding Material;

	/**
	 * Output settings this surface needs differently from its surface in the tattoo config. The host passes them to the tool with
	 * the materials (UCharacterEditTattooBuilderTool::SetSurfaceOutputSettings) and to Assembly (FCharacterTattooBuilderOfflineRequest).
	 */
	UPROPERTY(EditAnywhere, Category = "Tattoo Builder")
	FCharacterTattooBuilderOutputSettings OutputSettings;
};

/**
 * How the tattoo builder of a set of appearances maps to their materials: the slots and parameters each surface's maps
 * are written to. The appearances choose the tattoo builder config (UCharacterMaterialAppearance::TattooBuilder).
 */
USTRUCT(meta = (PythonType))
struct FCharacterMaterialEditTattooBuilderMapping
{
	GENERATED_BODY()

	/**
	 * The appearances this entry applies to (keys of the config set's Appearances). Empty applies to every appearance that
	 * no other entry names.
	 */
	UPROPERTY(EditAnywhere, Category = "Tattoo Builder", meta = (GetOptions = "GetAppearanceOptions"))
	TArray<FName> Appearances;

	/** One binding per surface. */
	UPROPERTY(EditAnywhere, Category = "Tattoo Builder", meta = (TitleProperty = "Surface"))
	TArray<FCharacterTattooBuilderSurfaceBinding> SurfaceBindings;

	/** True when InAppearanceName is one of Appearances. */
	UE_API bool NamesAppearance(FName InAppearanceName) const;

	/** The binding of InSurface, or null when the entry doesn't map it. */
	UE_API const FCharacterTattooBuilderSurfaceBinding* FindBinding(FName InSurface) const;

	/** Every binding's output settings, by surface. */
	UE_API TMap<FName, FCharacterTattooBuilderOutputSettings> GetOutputSettings() const;
};

/** An appearance's tattoo builder: its settings (the config) and the mapping entry that binds its surfaces to materials. */
struct FCharacterTattooBuilderAppearanceSetup
{
	const FCharacterTattooBuilderAppearanceSettings* Settings = nullptr;

	/** Null when no mapping covers the appearance: the maps are composited but bound nowhere. */
	const FCharacterMaterialEditTattooBuilderMapping* Mapping = nullptr;

	bool IsSet() const
	{
		return Settings != nullptr;
	}
};

/**
 * Maps the tattoo builder's surfaces to material slots and parameters, per set of appearances. Applies nothing itself:
 * the tattoo builder tool writes the maps when it composites them.
 */
UCLASS(MinimalAPI, EditInlineNew, DisplayName = "Tattoo Builder Mappings", meta = (PythonType))
class UCharacterMaterialEditTattooBuilderMappings : public UCharacterMaterialEditMapping
{
	GENERATED_BODY()

public:
	/** The mapping entries; an appearance uses the entry that names it, else the one with no appearances. */
	UPROPERTY(EditAnywhere, Category = "Mappings", meta = (TitleProperty = "{Appearances}"))
	TArray<FCharacterMaterialEditTattooBuilderMapping> Mappings;

	/** The entry InAppearanceName uses: the one that names it, else the one with no appearances, else null. */
	UE_API const FCharacterMaterialEditTattooBuilderMapping* FindMapping(FName InAppearanceName) const;

	/**
	 * InAppearanceName's tattoo builder in InConfigSet: unset when the appearance doesn't use it. The mapping entry comes from
	 * the first tattoo builder mappings of the set's configs that has one for the appearance.
	 */
	static UE_API FCharacterTattooBuilderAppearanceSetup FindSetup(const UCharacterMaterialEditConfigSet* InConfigSet, FName InAppearanceName);

	/**
	 * The tattoo builder config a character editor uses on InConfigSet: InAppearanceName's when that appearance uses the tattoo
	 * builder (null if its assigned config fails to load), else the default appearance's, else the first appearance's that has one.
	 * Null when none does.
	 */
	static UE_API UCharacterTattooBuilderConfig* FindConfig(const UCharacterMaterialEditConfigSet* InConfigSet, FName InAppearanceName);

	//~Begin UCharacterMaterialEditMapping interface
	/** Every binding's texture parameters, constant textures and scalars, on its slots. */
	UE_API virtual void GetWrittenParameters(TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const override;

	/** The parameters of the entry InAppearanceName uses; none when that appearance doesn't use the tattoo builder. */
	UE_API virtual void GetWrittenParametersForAppearance(FName InAppearanceName, TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const override;

	/** The tattoo builder tool writes the maps onto the slot MIDs when it composites them. */
	UE_API virtual bool WritesSlotsOutsideApply() const override;
	//~End UCharacterMaterialEditMapping interface

private:
	/** The slots of every surface binding. */
	TArray<FCharacterMaterialMeshSlot> GetBindingSlots() const;

	/** Backs the entries' Appearances combobox: the appearances that use the tattoo builder. */
	UFUNCTION()
	TArray<FName> GetAppearanceOptions() const;

	/** Backs the bindings' Surface combobox: the surfaces of the tattoo builder configs of those appearances. */
	UFUNCTION()
	TArray<FName> GetSurfaceOptions() const;

	/** Backs the bindings' texture parameter comboboxes: texture parameters of the bound slots' reference materials. */
	UFUNCTION()
	TArray<FName> GetTextureParameterOptions() const;

	/** Backs the bindings' scalar keys: scalar parameters of the bound slots' reference materials. */
	UFUNCTION()
	TArray<FName> GetScalarParameterOptions() const;
};

#undef UE_API
