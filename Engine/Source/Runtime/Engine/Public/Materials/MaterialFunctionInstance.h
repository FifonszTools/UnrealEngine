// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceEngineData.h"
#include "StaticParameterSet.h"
#include "MaterialFunctionInstance.generated.h"

#define UE_API ENGINE_API

/**
 * A material function instance defines parameter overrides for a parent material function.
 */
UCLASS(hidecategories=object, MinimalAPI)
class UMaterialFunctionInstance : public UMaterialFunctionInterface
{
	GENERATED_UCLASS_BODY()

	UE_API void SetParent(UMaterialFunctionInterface* NewParent);

	virtual EMaterialFunctionUsage GetMaterialFunctionUsage() override;

	/** Parent function. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category=MaterialFunctionInstance, AssetRegistrySearchable)
	TObjectPtr<UMaterialFunctionInterface> Parent;

	/** Base function. */
	UPROPERTY(AssetRegistrySearchable)
	TObjectPtr<UMaterialFunctionInterface> Base;

	/** Scalar parameters. */
	UPROPERTY(EditAnywhere, Category=MaterialFunctionInstance)
	TArray<struct FScalarParameterValue> ScalarParameterValues;

	/** Vector parameters. */
	UPROPERTY(EditAnywhere, Category=MaterialFunctionInstance)
	TArray<struct FVectorParameterValue> VectorParameterValues;

	/** DoubleVector parameters. */
	UPROPERTY(EditAnywhere, Category = MaterialFunctionInstance)
	TArray<struct FDoubleVectorParameterValue> DoubleVectorParameterValues;

	/** Texture parameters. */
	UPROPERTY(EditAnywhere, Category=MaterialFunctionInstance)
	TArray<struct FTextureParameterValue> TextureParameterValues;

	/** Texture Collection parameters. */
	UPROPERTY(EditAnywhere, Category=MaterialFunctionInstance)
	TArray<struct FTextureCollectionParameterValue> TextureCollectionParameterValues;

	/** Parameter Collection parameters. */
	UPROPERTY(EditAnywhere, Category=MaterialFunctionInstance)
	TArray<struct FParameterCollectionParameterValue> ParameterCollectionParameterValues;

	/** Font parameters. */
	UPROPERTY(EditAnywhere, Category=MaterialFunctionInstance)
	TArray<struct FFontParameterValue> FontParameterValues;

	/** Static switch parameters. */
	UPROPERTY(EditAnywhere, Category=MaterialFunctionInstance)
	TArray<struct FStaticSwitchParameter> StaticSwitchParameterValues;

	/** Static component mask parameters. */
	UPROPERTY(EditAnywhere, Category=MaterialFunctionInstance)
	TArray<struct FStaticComponentMaskParameter> StaticComponentMaskParameterValues;

	/** Runtime virtual texture parameters. */
	UPROPERTY(EditAnywhere, Category = MaterialFunctionInstance)
	TArray<struct FRuntimeVirtualTextureParameterValue> RuntimeVirtualTextureParameterValues;

	/** Sparse volume texture parameters. */
	UPROPERTY(EditAnywhere, Category = MaterialFunctionInstance)
	TArray<struct FSparseVolumeTextureParameterValue> SparseVolumeTextureParameterValues;

	/** Toon profile parameters. */
	UPROPERTY(EditAnywhere, Category = MaterialFunctionInstance)
	TArray<struct FToonProfileParameterValue> ToonProfileParameterValues;

	/** Material cache field parameters. Assigned by the system that owns the geometry, not authored. */
	UPROPERTY()
	TArray<struct FMaterialCacheFieldParameterValue> MaterialCacheFieldParameterValues;

	/** Final instances only let their descendants change values that do not change shader code. */
	UPROPERTY(EditAnywhere, Category=Material)
	uint8 bFinal : 1;

#if WITH_EDITORONLY_DATA
	/** Static switch overrides a final ancestor does not allow, moved out of StaticSwitchParameterValues. See EnforceFinal. */
	UPROPERTY()
	TArray<struct FStaticSwitchParameter> FinalStashStaticSwitchParameterValues;

	/** Static component mask overrides a final ancestor does not allow, moved out of StaticComponentMaskParameterValues. See EnforceFinal. */
	UPROPERTY()
	TArray<struct FStaticComponentMaskParameter> FinalStashStaticComponentMaskParameterValues;
#endif // WITH_EDITORONLY_DATA

	/** Returns true if this instance stores a static switch or static component mask entry with bOverride set. */
	UE_API bool HasStaticPermutationOverrides() const;

#if WITH_EDITOR
	UE_API void UpdateParameterSet();
	UE_API void OverrideMaterialInstanceParameterValues(class UMaterialInstance* Instance);

	/** Returns this instance if it is final, else its nearest final function instance ancestor, else null. */
	UE_API UMaterialFunctionInstance const* FindFinalInstance() const;

	/** Returns true if this instance or any function instance in its parent chain is final. */
	UE_API bool IsFinalOrHasFinalAncestor() const;

	/** Returns the nearest final function instance strictly above this instance, else null. */
	UE_API UMaterialFunctionInstance const* FindFinalAncestor() const;

	/** Returns false when a function instance in the parent chain is final, so this instance may not override static parameters. */
	UE_API bool IsStaticPermutationAllowed() const;

	/**
	 * Keeps the rule that an instance below a final ancestor stores no static switch or component mask override, so every reader
	 * of them sees what materials compile it with. Overrides that break the rule are moved to the FinalStash arrays, or dropped
	 * if overrides are already stashed there. Without a final ancestor the overrides stashed are put back.
	 *
	 * Called on load, when the parent changes, when the function instance editor applies its values and for loaded descendants
	 * when bFinal changes. Changes stored data only, the caller recompiles. Does not dirty the package, the result is the same
	 * every time the instance loads. Returns true if anything changed.
	 */
	UE_API bool EnforceFinal();

	/**
	 * Calls EnforceFinal on every loaded function instance below this one, after its bFinal or parent changed. Returns true
	 * if any changed. The caller recompiles.
	 */
	UE_API bool EnforceFinalOnDescendants();

	/** Returns true if static overrides of this instance are stashed for a final ancestor, see EnforceFinal. */
	UE_API bool HasStashedStaticPermutationOverrides() const;

	/** Returns true if a static switch or component mask override of the parameter InParameterName is stashed for a final ancestor. */
	UE_API bool IsStaticParameterStashedForFinal(FName InParameterName) const;

	/**
	 * Discards the static overrides stashed for a final ancestor, so they do not come back if the instance stops having one.
	 * Returns false if there were none. Materials using it compile the same code.
	 */
	UE_API bool ClearStashedStaticPermutationOverrides();
#endif // WITH_EDITOR

	//~ Begin UMaterialFunctionInterface interface
	virtual bool IsFinal() const override { return bFinal != 0; }
#if WITH_EDITOR
	virtual void UpdateFromFunctionResource() override;
	virtual void GetInputsAndOutputs(TArray<struct FFunctionExpressionInput>& OutInputs, TArray<struct FFunctionExpressionOutput>& OutOutputs) const override;
#endif
	virtual bool ValidateFunctionUsage(class FMaterialCompiler* Compiler, const FFunctionExpressionOutput& Output) override;

	virtual void PostLoad() override;
#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	virtual void PostTransacted(const FTransactionObjectEvent& TransactionEvent) override;
	virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;
	virtual EDataValidationResult IsDataValid(class FDataValidationContext& Context) const override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, const struct FFunctionExpressionOutput& Output) override;
	virtual void LinkIntoCaller(const TArray<FFunctionExpressionInput>& CallerInputs) override;
	virtual void UnlinkFromCaller() override;
#endif

#if WITH_EDITORONLY_DATA
	virtual void Serialize(FArchive& Ar) override;
	virtual bool IsDependent(UMaterialFunctionInterface* OtherFunction) override;
	UE_API virtual bool IterateDependentFunctions(TFunctionRef<bool(UMaterialFunctionInterface*)> Predicate) const override;
	UE_API virtual void GetDependentFunctions(TArray<UMaterialFunctionInterface*>& DependentFunctions) const override;
	virtual bool GetParentFunction(UMaterialFunctionInterface*& OutParent) const override { OutParent = Parent; return true; }
#endif

#if WITH_EDITOR
	virtual UMaterialInterface* GetPreviewMaterial() override;
	virtual void UpdateInputOutputTypes() override;
	virtual bool HasFlippedCoordinates() const override;
#endif

	virtual UMaterialFunction* GetBaseFunction(FMFRecursionGuard RecursionGuard = FMFRecursionGuard()) override;
	virtual const UMaterialFunction* GetBaseFunction(FMFRecursionGuard RecursionGuard = FMFRecursionGuard()) const override;
	UE_API virtual UMaterialFunctionInterface* GetBaseFunctionInterface() override;
	UE_API virtual const UMaterialFunctionInterface* GetBaseFunctionInterface() const override;

#if WITH_EDITOR
	virtual bool GetParameterOverrideValue(EMaterialParameterType Type, const FName& ParameterName, FMaterialParameterMetadata& OutValue, FMFRecursionGuard RecursionGuard = FMFRecursionGuard()) const override;
#endif // WITH_EDITOR
	//~ End UMaterialFunctionInterface interface

protected:
#if WITH_EDITORONLY_DATA
	UPROPERTY(transient)
	TObjectPtr<class UMaterialInstanceConstant> PreviewMaterial;
#endif // WITH_EDITORONLY_DATA
};

#undef UE_API
