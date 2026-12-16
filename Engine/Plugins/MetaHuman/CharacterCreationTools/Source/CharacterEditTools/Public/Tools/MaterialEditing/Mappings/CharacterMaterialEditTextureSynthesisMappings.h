// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Internationalization/Text.h"
#include "StructUtils/StructView.h"
#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"
#include "UObject/NameTypes.h"
#include "UObject/PropertyText.h"
#include "Templates/Function.h"

#include "CharacterMaterialEditTextureSynthesisMappings.generated.h"

#define UE_API CHARACTEREDITTOOLS_API

class UCharacterMaterialEditConfig;
class UCharacterMaterialEditConfigSet;
struct FCharacterTextureSynthesisModelSettings;

/**
 * A scalar parameter that a texture binding sets on its slot's material together with the texture, such as a switch that
 * makes the material read the texture parameter instead of a color of its own.
 */
USTRUCT()
struct FCharacterTextureSynthesisScalarParameter
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (GetOptions = "GetScalarParameterOptions"))
	FName Name;

	UPROPERTY(EditAnywhere, Category = "Texture Synthesis")
	float Value = 1.0f;

	bool operator==(const FCharacterTextureSynthesisScalarParameter& InOther) const = default;
};

/** Where one synthesized texture goes: a texture parameter on the materials of its slots. */
USTRUCT()
struct FCharacterTextureSynthesisBinding
{
	GENERATED_BODY()

	/** The model output that goes to the slots, by the name of its entry in the model's outputs enum. */
	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (GetOptions = "GetOutputOptions"))
	FName Output;

	/** The mesh slots this entry is applied to. */
	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (TitleProperty = "{MeshName} -> {MaterialSlotName}"))
	TArray<FCharacterMaterialMeshSlot> TargetMaterialSlots;

	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (GetOptions = "GetTextureParameterOptions"))
	FName TextureParameter;

	/** Set on the slots' materials whenever a synthesized texture is written to TextureParameter, and left to the material otherwise. */
	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (TitleProperty = "{Name} = {Value}"))
	TArray<FCharacterTextureSynthesisScalarParameter> ScalarParameters;

	bool operator==(const FCharacterTextureSynthesisBinding& InOther) const = default;
};

/**
 * A field of the inputs that is written straight to a material parameter of its slots, such as the skin color to the body
 * material's base color. The parameter type follows the field: a color a vector, a number or bool a scalar, a texture a texture.
 */
USTRUCT()
struct FCharacterTextureSynthesisParameterBinding
{
	GENERATED_BODY()

	/** The field of the model's inputs struct to write; a dot path inside grouping structs. */
	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (GetOptions = "GetInputFieldOptions"))
	FName InputField;

	/** The mesh slots this entry is applied to. */
	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (TitleProperty = "{MeshName} -> {MaterialSlotName}"))
	TArray<FCharacterMaterialMeshSlot> TargetMaterialSlots;

	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (GetOptions = "GetBindingParameterOptions"))
	FName MaterialParameter;

	/** Whether the binding names a field, a parameter and at least one slot. */
	UE_API bool IsComplete() const;

	bool operator==(const FCharacterTextureSynthesisParameterBinding& InOther) const = default;
};

/**
 * How the model of a set of appearances maps to the config: the property that holds its inputs, the slots that receive
 * its outputs and the inputs written straight to material parameters. The appearances choose the model and its options
 * (UCharacterMaterialAppearance::TextureSynthesis).
 */
USTRUCT()
struct FCharacterMaterialEditTextureSynthesisMapping
{
	GENERATED_BODY()

	/**
	 * The appearances this entry applies to (keys of the config set's Appearances). Empty applies to every appearance that
	 * no other entry names.
	 */
	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (GetOptions = "GetAppearanceOptions"))
	TArray<FName> Appearances;

	/** The property of the config's property bag that holds the inputs, of the model's inputs struct; a dot path inside grouping structs. */
	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (GetOptions = "GetTextureSynthesisPropertyOptions"))
	FName InputsProperty;

	/** The slots that receive each synthesized texture. */
	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (TitleProperty = "{Output} -> {TextureParameter}"))
	TArray<FCharacterTextureSynthesisBinding> TextureBindings;

	/**
	 * The inputs written to material parameters. While the texture synthesis tool synthesizes for the appearance, it
	 * writes them with the textures, from the inputs the shown textures were made from; otherwise (no tool, no session,
	 * no head, a model that failed to load) they are written whenever the inputs change.
	 */
	UPROPERTY(EditAnywhere, Category = "Texture Synthesis", meta = (TitleProperty = "{InputField} -> {MaterialParameter}"))
	TArray<FCharacterTextureSynthesisParameterBinding> ParameterBindings;

	/** The dot path of InBinding's field in the config's property bag. */
	UE_API FName GetInputPath(const FCharacterTextureSynthesisParameterBinding& InBinding) const;

	/** Whether Appearances names InAppearanceName; an empty list names none (see FindMapping). */
	UE_API bool NamesAppearance(FName InAppearanceName) const;

	/** The outputs the bindings that name a slot and a texture parameter request, each once, in binding order. */
	UE_API TArray<FName> GetBoundOutputs() const;

	/** The slot parameters the complete parameter bindings write. */
	UE_API TArray<FCharacterMaterialEditParameterTarget> GetParameterBindingTargets() const;

	/** Whether at least one binding names an output, a slot and a texture parameter: whether there is anything to request. */
	UE_API bool HasBindings() const;

	bool operator==(const FCharacterMaterialEditTextureSynthesisMapping& InOther) const = default;
};

/**
 * The texture synthesis of one appearance, resolved: its model settings and the mapping entry that applies to it. Points
 * into the config set, so it is valid until the config set is edited; resolve it again rather than keeping it.
 */
struct FCharacterTextureSynthesisSetup
{
	const FCharacterTextureSynthesisModelSettings* ModelSettings = nullptr;
	const FCharacterMaterialEditTextureSynthesisMapping* Mapping = nullptr;

	/** The config whose property bag holds the inputs (the one with the texture synthesis mapping). */
	FName InputsConfigName;

	/** Whether the appearance synthesizes: it has a model and a mapping entry with at least one binding. */
	bool IsValid() const
	{
		return ModelSettings && Mapping && Mapping->HasBindings();
	}
};

/**
 * Maps texture synthesis to the config whose property bag holds its inputs: per set of appearances, the inputs property,
 * the slots each output goes to and the inputs written straight to material parameters. Writes only the parameter bindings, of
 * the entry of the shown appearance when it uses texture synthesis: synthesis is asynchronous and per character, so the
 * texture synthesis tool adds the writes of the synthesized textures when they arrive.
 */
UCLASS(MinimalAPI, EditInlineNew, DisplayName = "Texture Synthesis Mappings")
class UCharacterMaterialEditTextureSynthesisMappings : public UCharacterMaterialEditMapping
{
	GENERATED_BODY()

public:
	/** The FCharacterMaterialEditLeafStruct::MappingKind of the inputs structs this mapping kind reads. */
	static UE_API const FName LeafMappingKind;

	/** The mapping entries; an appearance uses the entry that names it, else the one with no appearances. */
	UPROPERTY(EditAnywhere, Category = "Mappings", meta = (TitleProperty = "{Appearances}: {InputsProperty}"))
	TArray<FCharacterMaterialEditTextureSynthesisMapping> Mappings;

	/**
	 * The texture synthesis mapping of InConfigSet: the first config with one, named OutConfigName. Null when there is none.
	 */
	static UE_API const UCharacterMaterialEditTextureSynthesisMappings* Find(const UCharacterMaterialEditConfigSet* InConfigSet, FName& OutConfigName);

	/**
	 * The texture synthesis of the appearance InAppearanceName of InConfigSet: its model settings when it allows texture
	 * synthesis, and the mapping entry that applies to it. Loads nothing.
	 */
	static UE_API FCharacterTextureSynthesisSetup FindSetup(const UCharacterMaterialEditConfigSet* InConfigSet, FName InAppearanceName);

	/** InState's inputs at InInputsProperty, a value of InInputsStruct, or empty when the property is missing or of another type. */
	static UE_API FConstStructView ReadInputs(FName InInputsProperty, const UScriptStruct* InInputsStruct, FConstStructView InState);

	/**
	 * Adds the writes of InMapping's parameter bindings from InInputs, a value of its model's inputs struct (not the property bag),
	 * at InPriority.
	 */
	static UE_API void GatherParameterBindingWrites(
		const FCharacterMaterialEditTextureSynthesisMapping& InMapping,
		FConstStructView InInputs,
		ECharacterMaterialEditWritePriority InPriority,
		TArray<FCharacterMaterialEditWrite>& OutWrites);

	/**
	 * Adds the writes of InMapping's texture bindings whose output InFindTexture has a texture for: the texture and the scalars the
	 * material reads it with, on every bound slot, at InPriority.
	 */
	static UE_API void GatherTextureBindingWrites(
		const FCharacterMaterialEditTextureSynthesisMapping& InMapping,
		TFunctionRef<UTexture*(FName)> InFindTexture,
		ECharacterMaterialEditWritePriority InPriority,
		TArray<FCharacterMaterialEditWrite>& OutWrites);

	/** The entry that names InAppearanceName, else the first entry with no appearances; null when none applies. */
	UE_API const FCharacterMaterialEditTextureSynthesisMapping* FindMapping(FName InAppearanceName) const;

	/**
	 * Checks the entries against the appearances of the owning config set: every appearance that uses texture synthesis
	 * has an entry, no appearance is named twice, each inputs property is of the inputs struct of the models of its
	 * appearances, every binding names an output of those models, and every parameter binding a field of their inputs that
	 * can be written to a parameter no texture binding writes. One message per problem.
	 */
	UE_API void Validate(TArray<FText>& OutErrors) const;

	/**
	 * The checks of Validate that concern the appearance InAppearanceName, which uses texture synthesis with
	 * InModelSettings: an entry applies to it, no other entry names it too, and the entry's inputs property and bindings
	 * fit its model. One message per problem.
	 */
	UE_API void ValidateAppearance(FName InAppearanceName, const FCharacterTextureSynthesisModelSettings& InModelSettings, TArray<FText>& OutErrors) const;

	//~Begin UCharacterMaterialEditMapping interface
	/** The InputsProperty of every entry. */
	UE_API virtual TArray<FName> GetMappedProperties() const override;

	/** The texture parameter of every binding, the scalar parameters each binding sets with it, and every parameter binding's parameter. */
	UE_API virtual void GetWrittenParameters(TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const override;

	/**
	 * The parameter bindings of the entry of InAppearanceName, when that appearance uses texture synthesis: what GatherWrites
	 * writes. The textures are the texture synthesis tool's and need no restoring on a new material, which it writes again.
	 */
	UE_API virtual void GetWrittenParametersForAppearance(FName InAppearanceName, TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const override;

	/**
	 * The parameter bindings of the entry of the context's appearance, when that appearance uses texture synthesis, from the
	 * edited state. The texture synthesis tool adds the textures and, while a texture is to come, the bindings of the inputs it
	 * was made from, at a higher priority.
	 */
	UE_API virtual void GatherWrites(const FCharacterMaterialEditApplyContext& InContext, TArray<FCharacterMaterialEditWrite>& OutWrites) const override;
	//~End UCharacterMaterialEditMapping interface

#if WITH_EDITOR
	/** A binding added to an entry gets the first output of the model of the entry's appearances. */
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& InPropertyChangedEvent) override;
#endif

private:
	/** The model settings of the texture synthesis appearances InMapping applies to. */
	TArray<const FCharacterTextureSynthesisModelSettings*> GetAppliedModelSettings(const FCharacterMaterialEditTextureSynthesisMapping& InMapping) const;

	/** Backs the entries' Appearances combobox: the appearances that allow texture synthesis. */
	UFUNCTION()
	TArray<FName> GetAppearanceOptions() const;

	/** Backs the bindings' Output combobox: the outputs of the models of the texture synthesis appearances, with their display names. */
	UFUNCTION()
	TArray<FPropertyTextFName> GetOutputOptions() const;

	/** Backs the bindings' TextureParameter combobox: texture parameters of the bound slots' reference materials. */
	UFUNCTION()
	TArray<FName> GetTextureParameterOptions() const;

	/** Backs the bindings' scalar parameter Name combobox: scalar parameters of the bound slots' reference materials. */
	UFUNCTION()
	TArray<FName> GetScalarParameterOptions() const;

	/** Backs the parameter bindings' InputField combobox: the writable fields of the inputs structs of the texture synthesis appearances' models. */
	UFUNCTION()
	TArray<FName> GetInputFieldOptions() const;

	/** Backs the parameter bindings' MaterialParameter combobox: scalar, vector and texture parameters of the parameter-bound slots' reference materials. */
	UFUNCTION()
	TArray<FName> GetBindingParameterOptions() const;
};

#undef UE_API
