// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Core
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Math/Color.h"
#include "Misc/Optional.h"

// CoreUObject
#include "StructUtils/StructView.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/WeakObjectPtr.h"

// CharacterEditTools
#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"

#include "CharacterMaterialEditMapping.generated.h"

#define UE_API CHARACTEREDITTOOLS_API

class FProperty;
class UMaterialInstanceDynamic;
class UCharacterMaterialEditConfig;
class UCharacterMaterialEditConfigSet;
class UTexture;
struct FCharacterMaterialEditTextureSelectionState;

/** One concrete material target. The host owns the material's lifetime. */
USTRUCT()
struct FCharacterMaterialEditTarget
{
	GENERATED_BODY()

	UPROPERTY()
	FCharacterMaterialMeshSlot Slot;

	UPROPERTY()
	TWeakObjectPtr<UMaterialInstanceDynamic> Material;

	/** False when the slot holds an override that does not inherit parameters; edits must not write to it. */
	UPROPERTY()
	bool bAcceptsEdits = true;

	/** Parameters edits must not write to this slot. */
	UPROPERTY()
	TArray<FName> SkippedParameters;
};

/** One material parameter on one slot, as a mapping writes it. */
struct FCharacterMaterialEditParameterTarget
{
	FCharacterMaterialMeshSlot Slot;
	FName Parameter;

	bool operator==(const FCharacterMaterialEditParameterTarget& InOther) const = default;
};

UE_API uint32 GetTypeHash(const FCharacterMaterialEditParameterTarget& InTarget);

/**
 * Which of the writes to one slot parameter lands: the highest priority, and of equal ones the last gathered (the config edited
 * last, later mappings, then the writes other tools add).
 */
enum class ECharacterMaterialEditWritePriority : uint8
{
	/** A default that only holds while nothing else writes the parameter (a custom texture switch turned off). */
	Fallback,
	/** A value of the edited state. */
	Normal,
	/** Generated content and the values that go with it (synthesized textures), over the state's plain values. */
	Generated,
	/** An explicit choice of the user (a custom texture), over generated content. */
	Override,
};

/**
 * One slot parameter of one storage type. A material keeps scalars, vectors and textures apart, so a scalar and a texture of the
 * same name are two parameters.
 */
struct FCharacterMaterialEditWriteKey
{
	FCharacterMaterialEditParameterTarget Target;

	/** Scalar, Vector or Texture; a toggle is stored as a scalar. */
	ECharacterMaterialEditParameterType Type = ECharacterMaterialEditParameterType::Scalar;

	bool operator==(const FCharacterMaterialEditWriteKey& InOther) const = default;
};

UE_API uint32 GetTypeHash(const FCharacterMaterialEditWriteKey& InKey);

/**
 * One value for one slot parameter. Writers describe what they want; FCharacterMaterialEditWriteResolver decides what lands on
 * the materials, so no writer needs to know about the others.
 */
struct FCharacterMaterialEditWrite
{
	FCharacterMaterialEditParameterTarget Target;
	ECharacterMaterialEditWritePriority Priority = ECharacterMaterialEditWritePriority::Normal;

	/** Scalar, Vector or Texture; a toggle is written as a scalar. */
	ECharacterMaterialEditParameterType Type = ECharacterMaterialEditParameterType::Scalar;

	/**
	 * Another parameter of the same slot this write is meaningless without (the texture a switch selects). The write is dropped
	 * when the slot restrictions refuse that parameter. None for a write that stands alone.
	 */
	FName RequiredParameter;

	float Scalar = 0.0f;
	FLinearColor Vector = FLinearColor::Black;

	/** Loaded only when the write lands and differs from what the material got last. */
	TSoftObjectPtr<UTexture> Texture;

	static UE_API FCharacterMaterialEditWrite MakeScalar(const FCharacterMaterialMeshSlot& InSlot, FName InParameter, float InValue,
		ECharacterMaterialEditWritePriority InPriority = ECharacterMaterialEditWritePriority::Normal);
	static UE_API FCharacterMaterialEditWrite MakeVector(const FCharacterMaterialMeshSlot& InSlot, FName InParameter, const FLinearColor& InValue,
		ECharacterMaterialEditWritePriority InPriority = ECharacterMaterialEditWritePriority::Normal);
	static UE_API FCharacterMaterialEditWrite MakeTexture(const FCharacterMaterialMeshSlot& InSlot, FName InParameter, const TSoftObjectPtr<UTexture>& InValue,
		ECharacterMaterialEditWritePriority InPriority = ECharacterMaterialEditWritePriority::Normal);

	/** Whether InOther puts the same value of the same type on a material (the priority does not count). */
	UE_API bool HasSameValue(const FCharacterMaterialEditWrite& InOther) const;

	/** What this write competes with: the same slot parameter of the same storage type. */
	UE_API FCharacterMaterialEditWriteKey GetKey() const;

	/** "Mesh.Slot:Parameter=Value", for the log. */
	UE_API FString ToString() const;
};

/**
 * The context mappings gather their writes in: the source state, the appearance it is shown with, and reflection helpers to
 * read its properties. Holds references; must not outlive the caller.
 */
struct FCharacterMaterialEditApplyContext
{
	/** The source value being applied (the tool's working state). */
	FConstStructView StateView;

	/** The materials UCharacterMaterialEditMapping::Apply() writes; GatherWrites does not use them. */
	TConstArrayView<FCharacterMaterialEditTarget> TargetMaterials;

	/** The appearance the targets show, for mappings scoped to appearances; None when the host has none. */
	FName AppearanceName;

	/** The property at a dot path of StateView, or null when the path does not resolve. */
	UE_API const FProperty* FindProperty(FName InName) const;

	/** Reads a dot-path property as float (bool -> 0/1, double -> float, integer/enum -> numeric value). False when unresolved or non-scalar. */
	UE_API bool TryReadScalar(FName InName, float& OutValue) const;

	/**
	 * Reads a dot-path property of type InStruct as one value, for value types this header cannot name. The view
	 * borrows StateView memory; it is empty when the path is unresolved or of another type.
	 */
	UE_API FConstStructView TryReadStruct(FName InName, const UScriptStruct* InStruct) const;

	/**
	 * Reads a dot-path property of any registered leaf value type (FCharacterMaterialEditLeafStructRegistry), for
	 * mapping kinds that do not know the value type they forward. Empty when unresolved or not a leaf value.
	 */
	UE_API FConstStructView TryReadLeafStruct(FName InName) const;

	/** Reads a typed selection state. OutState borrows StateView memory and is null on failure. */
	UE_API bool TryReadTextureSelectionState(FName InName, const FCharacterMaterialEditTextureSelectionState*& OutState) const;

	/** Reads a dot-path FLinearColor, or FColor decoded from sRGB, property. False when unresolved or not a color. */
	UE_API bool TryReadColor(FName InName, FLinearColor& OutColor) const;

	/** Reads a dot-path texture property (hard or soft). False when unresolved or not a texture. */
	UE_API bool TryReadTexture(FName InName, UTexture*& OutTexture) const;

	/**
	 * Reads a dot-path texture property (hard or soft) without loading it. False when unresolved or not a texture property; a
	 * null texture reads as true with a null OutTexture, so that it restores the parameter.
	 */
	UE_API bool TryReadSoftTexture(FName InName, TSoftObjectPtr<UTexture>& OutTexture) const;
};

/**
 * The parameter type a property of InProperty's type is written as: a color a vector, a bool a toggle, a number or enum a
 * scalar, a texture a texture. Unset for other types and for null.
 */
UE_API TOptional<ECharacterMaterialEditParameterType> GetMaterialEditParameterTypeOf(const FProperty* InProperty);

/**
 * Base for one kind of property-to-material mapping group. Each subclass holds like-kind entries and describes what they
 * write (GatherWrites); a new kind is a new subclass, so the set is open. The material edit tool resolves the writes of every
 * mapping and of other tools together, so a mapping never writes materials or restores what it wrote. Authored inline under
 * config -> configset, the GetOptions helpers walk that outer chain. Only element-independent options live here (GetOptions
 * resolves against this group object); per-element filtering is done by the entries' type customizations.
 */
UCLASS(Abstract, EditInlineNew, CollapseCategories)
class UCharacterMaterialEditMapping : public UObject
{
	GENERATED_BODY()

public:
	/**
	 * Returns the full source dot-paths referenced by Apply. This does not validate targets.
	 * Overrides that read additional sources in Apply must also extend this list.
	 */
	UE_API virtual TArray<FName> GetMappedProperties() const;

	/**
	 * Adds every slot parameter Apply can write, so a config set can find configs that write the same one. Kinds that
	 * write parameters must override this; the base writes none.
	 */
	UE_API virtual void GetWrittenParameters(TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const;

	/**
	 * Adds the slot parameters this kind's GatherWrites (or, for WritesSlotsOutsideApply kinds, the other tool) writes while
	 * InAppearanceName is active; the ones nothing writes get the parent's value back on a fresh slot material. Defaults to every
	 * written parameter; kinds scoped to appearances or written by another tool narrow it.
	 */
	UE_API virtual void GetWrittenParametersForAppearance(FName InAppearanceName, TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const;

	/**
	 * Whether another tool writes this kind's parameters straight onto the slot MIDs (UCharacterMaterialEditTool::GetSlotMaterialInstances)
	 * rather than through the material edit tool's resolver. The material edit tool then makes sure those slots hold MIDs, and withholds
	 * them when an override excludes any of the parameters, since such writes bypass the slot restrictions.
	 */
	UE_API virtual bool WritesSlotsOutsideApply() const;

	/**
	 * Adds the values this group's entries put on their slots for the context's state. Loads nothing and writes no material.
	 * No-op base, for UI-only kinds that apply elsewhere.
	 */
	UE_API virtual void GatherWrites(const FCharacterMaterialEditApplyContext& InContext, TArray<FCharacterMaterialEditWrite>& OutWrites) const;

	/**
	 * Writes this group's entries alone onto the context's TargetMaterials, restoring the parameters it writes for the context's
	 * appearance (GetWrittenParametersForAppearance) and does not write now, unless another tool writes them (WritesSlotsOutsideApply). For hosts and tests that apply one mapping without the material edit tool.
	 */
	UE_API void Apply(const FCharacterMaterialEditApplyContext& InContext) const;

protected:
	/**
	 * What GatherSlotWrites writes: the state property to read, the type to read it as, and the parameter and slots to put it on.
	 * Holds a view of the slots; must not outlive the entry it was made from.
	 */
	struct FSlotWriteParams
	{
		/** The dot-path property of the context's state to read. */
		FName PropertyName;

		/** The type the property is read as, and the parameter written as. */
		ECharacterMaterialEditParameterType ParameterType = ECharacterMaterialEditParameterType::Scalar;

		/** The slots that get the value. */
		TConstArrayView<FCharacterMaterialMeshSlot> Slots;

		/** The material parameter written; None writes nothing. */
		FName MaterialParameter;

		ECharacterMaterialEditWritePriority Priority = ECharacterMaterialEditWritePriority::Normal;
	};

	/**
	 * Reads InParams' property as its parameter type and adds a write of it, at its priority, on each of its slots. Adds nothing
	 * when the property cannot be read as that type.
	 */
	static UE_API void GatherSlotWrites(
		const FCharacterMaterialEditApplyContext& InContext,
		const FSlotWriteParams& InParams,
		TArray<FCharacterMaterialEditWrite>& OutWrites);

	/** The owning config (the group is instanced under it), or null. */
	const UCharacterMaterialEditConfig* GetOwningConfig() const;

	/** The owning config set (carries the reference meshes), or null. */
	const UCharacterMaterialEditConfigSet* GetOwningConfigSet() const;

	/**
	 * The parameters of InTypes on the reference materials of InSlots (from the owning config set), sorted. Backs parameter
	 * comboboxes; loads the reference materials.
	 */
	TArray<FName> GetSlotParameterOptions(TConstArrayView<FCharacterMaterialMeshSlot> InSlots, TConstArrayView<EMaterialParameterType> InTypes,
		bool bInGlobalParametersOnly = false) const;

private:
	/** Reference-mesh names for an entry's MeshName combobox (the set's ReferenceMeshes keys). */
	UFUNCTION()
	TArray<FName> GetMeshNameOptions() const;

	/** Schema leaves eligible for a 1:1 mapping, for a direct entry's PropertyName combobox. */
	UFUNCTION()
	TArray<FName> GetPropertyOptions() const;

	/** Float/double schema leaves for a UV entry's PropertyU/PropertyV combos. */
	UFUNCTION()
	TArray<FName> GetScalarPropertyOptions() const;

	/** Schema leaves eligible to drive a texture selection, for a texture-selection entry's PropertyName combobox. */
	UFUNCTION()
	TArray<FName> GetTextureSelectionPropertyOptions() const;

	/** Leaf value structs that have no mapping kind of their own, for a texture synthesis entry's PropertyName combobox. */
	UFUNCTION()
	TArray<FName> GetTextureSynthesisPropertyOptions() const;
};

#undef UE_API
