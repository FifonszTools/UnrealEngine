// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Engine/DataAsset.h"
#include "Internationalization/Text.h"
#include "Materials/MaterialParameters.h"
#include "StructUtils/PropertyBag.h"
#include "Tools/MaterialEditing/CharacterTattooBuilderAppearanceSettings.h"
#include "Tools/MaterialEditing/CharacterTextureSynthesisModelSettings.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"
#include "UObject/SoftObjectPtr.h"

#include "CharacterMaterialEditConfig.generated.h"

#define UE_API CHARACTEREDITTOOLS_API

class UMaterialBakeAsset;
class UMaterialInterface;
class UCharacterMaterialEditMapping;
class UScriptStruct;
class USkinnedAsset;
class UTexture2D;
struct FPropertyChangedEvent;
struct FSkeletalMaterial;

/** The kind of material parameter a mapping entry writes. */
UENUM()
enum class ECharacterMaterialEditParameterType : uint8
{
	/** A bool property written as a scalar 0 or 1. */
	Toggle,
	/** A float property written as a scalar. */
	Scalar,
	/** An FLinearColor property written as a vector. */
	Vector,
	Texture,
};

/** How logical material slot names identify slots on the target asset. */
UENUM()
enum class ECharacterMaterialSlotReferenceMode : uint8
{
	/** Logical names match the target asset's material slot names. */
	SlotNames,
	/** Logical names resolve through each reference mesh's SlotIndices map. */
	SlotIndices,
};

/** One application target: a material slot on a named mesh (a ReferenceMeshes key). Mappings carry an array. */
USTRUCT(BlueprintType)
struct FCharacterMaterialMeshSlot
{
	GENERATED_BODY()

	/** The mesh this target lives on (a ReferenceMeshes key, e.g. "Face" / "Body"). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mapping", meta = (GetOptions = "GetMeshNameOptions"))
	FName MeshName;

	/** Material slot written to. A type customization filters the combobox to MeshName's slots. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mapping")
	FName MaterialSlotName;

	bool operator==(const FCharacterMaterialMeshSlot& InOther) const = default;
};

USTRUCT()
struct FCharacterMaterialTextureGroup
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Texture Group")
	TSoftObjectPtr<UTexture2D> Texture;
};

/**
 * Declarative schema mapping a property-bag struct's fields to material parameters. Mappings is a list of
 * instanced UCharacterMaterialEditMapping kinds (each its own UClass, so the set is open); application lives
 * in each mapping's Apply(). Combobox options come from the owning ConfigSet's ReferenceMeshes.
 */
UCLASS(MinimalAPI, EditInlineNew)
class UCharacterMaterialEditConfig : public UObject
{
	GENERATED_BODY()

public:
#if WITH_EDITOR
	//~Begin UObject interface
	virtual void PostInitProperties() override;
	virtual void PostLoad() override;
	virtual void PostDuplicate(bool bDuplicateForPIE) override;
	virtual void PostEditImport() override;
	//~End UObject interface
#endif

	/** Authored property bag whose generated struct is the mappings' source-side schema. */
	UPROPERTY(EditAnywhere, Category = "Config", meta = (ChildRowFeatures = "Extended", EnableCategories, PropertyBagSchemaClass = "/Script/CharacterEditToolsEditor.CharacterMaterialEditPropertyBagSchema"))
	FInstancedPropertyBag CustomPropertiesStruct;

#if WITH_EDITORONLY_DATA
	/** Editor-owned hierarchy layout. */
	UPROPERTY(Instanced)
	TObjectPtr<UObject> PropertyHierarchy;
#endif

	/** The mappings, one instanced UCharacterMaterialEditMapping subclass (direct / UV / texture-selection) each. */
	UPROPERTY(EditAnywhere, Instanced, Category = "Config")
	TArray<TObjectPtr<UCharacterMaterialEditMapping>> Mappings;

public:
	/** True when the property bag declares a non-empty schema. */
	UE_API bool IsPropertyBagBacked() const;

	/** Migrates an existing state to this config's schema and reconciles named custom texture entries, preserving overrides for retained names. Returns true if changed. */
	UE_API bool ReconcileState(FInstancedPropertyBag& InOutState) const;

	/** The schema struct (property bag's generated struct), or null when empty. Single point for schema reads. */
	UE_API const UScriptStruct* GetPropertiesStruct() const;

	/**
	 * True if InStruct maps as a whole value (e.g. FLinearColor) rather than a grouping struct to descend into. See
	 * FCharacterMaterialEditLeafStructRegistry.
	 */
	UE_API static bool IsLeafValueStruct(const UScriptStruct* InStruct);

	/** Schema leaves for a direct mapping's PropertyName combobox, excluding dedicated texture-selection states. */
	UE_API TArray<FName> GetPropertyOptions() const;

	/** Float/double leaves -- the only properties a UV channel can drive. */
	TArray<FName> GetScalarFloatOptions() const;

	/** Scalar FCharacterMaterialEditTextureSelectionState properties, including dot-separated paths within grouping structs. */
	UE_API TArray<FName> GetTextureSelectionOptions() const;

	/** Scalar InValueStruct properties, including dot-separated paths within grouping structs, for a mapping kind that reads one value type. */
	UE_API TArray<FName> GetStructPropertyOptions(const UScriptStruct* InValueStruct) const;

private:
#if WITH_EDITOR
	void SetupEditorData();
#endif
};

/** Logical material slots and reference materials for authoring mappings. */
USTRUCT()
struct FCharacterMaterialReferenceMesh
{
	GENERATED_BODY()

#if WITH_EDITORONLY_DATA
	/** Skinned Asset reference used to auto populate Slot Materials. */
	UPROPERTY(EditAnywhere, Category = "Config", meta = (DisplayName = "Reference Skinned Asset"))
	TSoftObjectPtr<USkinnedAsset> Mesh;
#endif

	/** Selects whether logical slot names identify target slots directly or through SlotIndices. */
	UPROPERTY(EditAnywhere, Category = "Config")
	ECharacterMaterialSlotReferenceMode SlotReferenceMode = ECharacterMaterialSlotReferenceMode::SlotNames;

	/** Reference material per logical slot for authoring. Seeded from Mesh and editable manually; hosts supply application materials. */
	UPROPERTY(EditAnywhere, Category = "Config")
	TMap<FName, TSoftObjectPtr<UMaterialInterface>> SlotMaterials;

	/** Logical slot names from SlotMaterials mapped to zero-based target material indices. Used in Slot Indices mode. */
	UPROPERTY(EditAnywhere, Category = "Config", meta = (EditCondition = "SlotReferenceMode == ECharacterMaterialSlotReferenceMode::SlotIndices", EditConditionHides, ClampMin = "0", UIMin = "0"))
	TMap<FName, int32> SlotIndices;

#if WITH_EDITOR
	/** Re-seeds SlotMaterials' keys from Mesh's slots, keeping existing assignments. No-op when Mesh is unset. */
	void SyncSlotMaterialsFromMesh();
#endif

	/**
	 * Maps each logical slot to the actual slot name in InMaterials (an asset's material slots). Fails, logging an
	 * error that names InSourceName and InReferenceMeshName, when the logical slots cannot be addressed by unique
	 * actual slot names, which name-keyed consumers such as mesh slots and assembly outputs require.
	 */
	UE_API bool ResolveMaterialSlots(TConstArrayView<FSkeletalMaterial> InMaterials, const FString& InSourceName,
		FName InReferenceMeshName, TMap<FName, FName>& OutResolvedSlots) const;
};

/** Materials an appearance applies to one reference mesh, keyed by logical slot name. */
UCLASS(EditInlineNew, MinimalAPI)
class UCharacterMaterialAppearanceSet : public UObject
{
	GENERATED_BODY()

public:
	/** Reference mesh this set targets, chosen from the config set's ReferenceMeshes. */
	UPROPERTY(EditAnywhere, Category = "Appearance", meta = (GetOptions = "GetReferenceMeshNames"))
	FName MeshName;

	/** Material per logical slot of the referenced mesh; resolved to actual slots like the mappings' slots. */
	UPROPERTY(EditAnywhere, Category = "Appearance", meta = (GetKeyOptions = "GetMeshMaterialSlots"))
	TMap<FName, TSoftObjectPtr<UMaterialInterface>> SlotMaterials;

private:
	/** Backs MeshName's combobox: the config set's reference mesh names. */
	UFUNCTION()
	TArray<FName> GetReferenceMeshNames() const;

	/** Backs SlotMaterials' key combobox: the selected reference mesh's logical slot names. */
	UFUNCTION()
	TArray<FName> GetMeshMaterialSlots() const;
};

/** Binds a bake entry to the logical slot whose resolved material it bakes and which receives its target material. */
USTRUCT()
struct FCharacterMaterialBakeBinding
{
	GENERATED_BODY()

	/** Entry of the appearance's BakeAsset; the slot's resolved material replaces the entry's source material. */
	UPROPERTY(EditAnywhere, Category = "Baking", meta = (GetOptions = "GetBakeEntryNames"))
	FName EntryName;

	/** Slot baked through the entry. The entry's target material is applied back onto this slot. */
	UPROPERTY(EditAnywhere, Category = "Baking")
	FCharacterMaterialMeshSlot Slot;
};

/** A selectable appearance: the material sets applied across the reference meshes. */
UCLASS(EditInlineNew, MinimalAPI)
class UCharacterMaterialAppearance : public UObject
{
	GENERATED_BODY()

public:
	/** Name shown for this appearance in the picker. */
	UPROPERTY(EditAnywhere, Category = "Appearance")
	FText DisplayName;

	/** Hidden appearances remain available to tools through their key. */
	UPROPERTY(EditAnywhere, Category = "Appearance")
	bool bUserSelectable = true;

	/** One material set per reference mesh. */
	UPROPERTY(EditAnywhere, Category = "Appearance", Instanced, meta = (TitleProperty = "MeshName"))
	TArray<TObjectPtr<UCharacterMaterialAppearanceSet>> MaterialSets;

#if WITH_EDITORONLY_DATA
	/** Whether this appearance can be previewed and assembled with its materials baked. */
	UPROPERTY(EditAnywhere, Category = "Baking")
	bool bAllowBaking = false;

	/**
	 * How this appearance's materials are baked, a UMaterialBakeAsset. Each bound entry bakes its slot's resolved
	 * material, after material overrides and parameters, instead of the entry's own source material.
	 *
	 * Typed as its base class because UMaterialBakeAsset lives in an editor-only module that non-editor targets don't
	 * have, and UHT has to resolve every property type. AllowedClasses limits the picker to the real class.
	 */
	UPROPERTY(EditAnywhere, Category = "Baking", Instanced, meta = (EditCondition = "bAllowBaking", EditConditionHides, AllowedClasses = "/Script/MaterialBakeTool.MaterialBakeAsset"))
	TObjectPtr<UDataAsset> BakeAsset;

	/** The slots baked, and the BakeAsset entries each is baked through. */
	UPROPERTY(EditAnywhere, Category = "Baking", meta = (EditCondition = "bAllowBaking", EditConditionHides, TitleProperty = "EntryName"))
	TArray<FCharacterMaterialBakeBinding> BakeBindings;
#endif

	/** Whether this appearance synthesizes textures. Appearances without it never run texture synthesis. */
	UPROPERTY(EditAnywhere, Category = "Texture Synthesis")
	bool bUseTextureSynthesis = false;

	/**
	 * The model this appearance synthesizes its textures with, and its options. The texture synthesis mapping configures
	 * which property holds the inputs and which slots receive the outputs.
	 */
	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (EditCondition = "bUseTextureSynthesis", EditConditionHides))
	FCharacterTextureSynthesisModelSettings TextureSynthesis;

	/** Whether this appearance can have tattoos. Appearances without it never show the tattoo builder. */
	UPROPERTY(EditAnywhere, Category = "Tattoo Builder")
	bool bUseTattooBuilder = false;

	/**
	 * The tattoo builder config this appearance uses. The tattoo builder mapping configures which slots receive each
	 * surface's maps and the material parameters they are written to.
	 */
	UPROPERTY(EditAnywhere, Category = "Tattoo Builder", meta = (EditCondition = "bUseTattooBuilder", EditConditionHides))
	FCharacterTattooBuilderAppearanceSettings TattooBuilder;

	/** Whether baking is allowed and configured: a bake asset of the bake tool's class and at least one bound slot. Always false without the editor. */
	UE_API bool CanBake() const;


#if WITH_EDITOR
	/** BakeAsset as the bake tool's class, or null if none is set. */
	UE_API UMaterialBakeAsset* GetBakeAsset() const;

	//~Begin UObject interface
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	/**
	 * The tattoo builder config, required when bUseTattooBuilder is set; the texture synthesis model of this appearance
	 * (FCharacterTextureSynthesisModelSettings::Validate) and the mapping entry that applies to it
	 * (UCharacterMaterialEditTextureSynthesisMappings::ValidateAppearance).
	 */
	UE_API virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
	//~End UObject interface

private:
	/** Backs the bake bindings' MeshName combobox: the config set's reference mesh names. */
	UFUNCTION()
	TArray<FName> GetMeshNameOptions() const;

	/** Backs the bake bindings' EntryName combobox: the names of BakeAsset's entries. */
	UFUNCTION()
	TArray<FName> GetBakeEntryNames() const;
#endif
};

/** A logical material slot of a reference mesh that users can replace in the Material Overrides tool. */
USTRUCT()
struct FCharacterMaterialEditOverride
{
	GENERATED_BODY()

	/** Logical slot on the owning reference mesh. */
	UPROPERTY(EditAnywhere, Category = "Material Overrides", meta = (GetOptions = "GetMaterialSlotOptions"))
	FName MaterialSlot;

	/** Name shown for this slot in the tool as "Label (Slot)"; just the slot name when empty. */
	UPROPERTY(EditAnywhere, Category = "Material Overrides")
	FText Label;

	/** Clear to list the slot without allowing an override. */
	UPROPERTY(EditAnywhere, Category = "Material Overrides")
	bool bAllowOverride = true;

	/** Appearances (keys of the config set's Appearances) this override may apply in. Empty allows every appearance. */
	UPROPERTY(EditAnywhere, Category = "Material Overrides", meta = (GetOptions = "GetAppearanceOptions"))
	TArray<FName> AllowedAppearances;

#if WITH_EDITORONLY_DATA
	/** Authoring aid only: its parameter names populate SkipInheritanceParameters' options. */
	UPROPERTY(EditAnywhere, Category = "Material Overrides")
	TSoftObjectPtr<UMaterialInterface> ReferenceMaterial;
#endif

	/** Parameters the material-edit configs must not write to this slot's override when it inherits parameters. */
	UPROPERTY(EditAnywhere, Category = "Material Overrides", meta = (GetOptions = "GetMaterialParameterOptions"))
	TArray<FName> SkipInheritanceParameters;
};

/** The overridable slots of one reference mesh; the owning map's key names the mesh. */
UCLASS(EditInlineNew, MinimalAPI)
class UCharacterMaterialEditOverrideConfig : public UObject
{
	GENERATED_BODY()

public:
	/** Slots of this mesh, in the order the tool shows them. */
	UPROPERTY(EditAnywhere, Category = "Material Overrides", meta = (TitleProperty = "MaterialSlot"))
	TArray<FCharacterMaterialEditOverride> Overrides;

private:
	/** Backs MaterialSlot's combobox: the logical slots of the reference mesh this config is keyed under. */
	UFUNCTION()
	TArray<FName> GetMaterialSlotOptions() const;

	/** Backs AllowedAppearances' combobox: every appearance key, including hidden ones. */
	UFUNCTION()
	TArray<FName> GetAppearanceOptions() const;

	/** Backs SkipInheritanceParameters' combobox: parameters of all entries' reference materials (it can't tell which entry it edits). */
	UFUNCTION()
	TArray<FName> GetMaterialParameterOptions() const;
};

/**
 * A character's or item's material setup: the reference meshes, the selectable appearances (per-slot materials),
 * the overridable slots, and the per-tool material-edit configs (resolved by tool name). References, not copies.
 */
UCLASS(MinimalAPI, BlueprintType)
class UCharacterMaterialEditConfigSet : public UDataAsset
{
	GENERATED_BODY()

public:
	//~Begin UObject interface
#if WITH_EDITOR
	/** Re-seeds reference mesh slot keys when a Mesh reference changes, and creates new override entries. */
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	/** The texture synthesis of every appearance that allows it (ValidateTextureSynthesis). */
	UE_API virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
#endif
	//~End UObject interface

	/** Named slot/material sets supplying mapping dropdowns and logical slot addressing. */
	UPROPERTY(EditAnywhere, Category = "Reference", DisplayName = "Reference Assets")
	TMap<FName, FCharacterMaterialReferenceMesh> ReferenceMeshes;

	/** Appearance name -> the material sets it applies across the reference meshes. */
	UPROPERTY(EditAnywhere, Category = "Appearance", Instanced)
	TMap<FName, TObjectPtr<UCharacterMaterialAppearance>> Appearances;

	/** Appearance used when none is persisted (a key into Appearances). */
	UPROPERTY(EditAnywhere, Category = "Appearance", meta = (GetOptions = "GetAppearanceNames"))
	FName DefaultAppearance;

	/** Maps a tool name (e.g. "Eyes", "Makeup") to the material-edit config that drives that tool. */
	UPROPERTY(EditAnywhere, Category = "Config", Instanced)
	TMap<FName, TObjectPtr<UCharacterMaterialEditConfig>> Configs;	

	/** Slots users may override, keyed by reference mesh name. Independent of appearances. */
	UPROPERTY(EditAnywhere, Category = "Material Overrides", Instanced, meta = (GetKeyOptions = "GetReferenceMeshNames"))
	TMap<FName, TObjectPtr<UCharacterMaterialEditOverrideConfig>> MaterialOverrides;

	/** Returns the config registered under InToolName, or null if none is registered under that name. */
	UE_API UCharacterMaterialEditConfig* FindConfig(FName InToolName) const;

	/** Returns the appearance registered under InName, or null. */
	UE_API const UCharacterMaterialAppearance* FindAppearance(FName InName) const;

	/** Logical slot names of a reference mesh (its SlotMaterials keys); empty for an unknown mesh. */
	UFUNCTION(meta = (PythonCallable))
	UE_API TArray<FName> GetReferenceMeshSlotNames(FName InMeshName) const;

	/**
	 * The problems of the texture synthesis of every appearance that allows it, one message each: its model
	 * (FCharacterTextureSynthesisModelSettings::Validate) and the mapping entry that applies to it
	 * (UCharacterMaterialEditTextureSynthesisMappings::Validate).
	 */
	UE_API TArray<FText> ValidateTextureSynthesis() const;

	/**
	 * Warns once per parameter when two configs write the same slot parameter. Their application order is the map's
	 * iteration order, so the later config silently overwrites the earlier one.
	 */
	UE_API void LogOverlappingConfigs() const;

private:
	/** Backs MaterialOverrides' key combobox: the keys in ReferenceMeshes. */
	UFUNCTION()
	TArray<FName> GetReferenceMeshNames() const;

	/** Backs DefaultAppearance's combobox: the keys in Appearances. */
	UFUNCTION()
	TArray<FName> GetAppearanceNames() const;
};

#undef UE_API
