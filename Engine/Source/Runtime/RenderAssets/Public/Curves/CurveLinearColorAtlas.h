// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/Texture2D.h"
#include "CurveLinearColorAtlas.generated.h"

#define UE_API RENDERASSETS_API

class UCurveLinearColor;
class UCurveLinearColorAtlasEditorOnlyData;

/** A texture with one row per gradient curve, baked from the curves in the editor. Materials sample a row by its curve's position. */
UCLASS(MinimalAPI, ScriptPackage=Engine)
class UCurveLinearColorAtlas : public UTexture2D
{
	GENERATED_UCLASS_BODY()

#if WITH_EDITORONLY_DATA
	// The editor data partial lives in another module, so it gets no generated access; it bakes the texture and tells materials about it
	friend struct FCurveAtlasEditorData;

	virtual FGuid BuildLightingGuid() override;
	virtual void PostInitProperties() override;
	static void DeclareConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass);
	virtual void Serialize(FArchive& Ar) override;

	UE_API bool GetEditorCurveIndex(const UCurveLinearColor* InCurve, int32& OutIndex) const;

	UFUNCTION(BlueprintCallable, Category = "Math|Curves")
	UE_API bool GetEditorCurvePosition(const UCurveLinearColor* InCurve, float& OutPosition) const;

	/** The curves baked into the atlas, one row each. They live in EditorOnlyData, so only editors load them; class defaults and archetypes have none. */
	UE_API TArray<TObjectPtr<UCurveLinearColor>>& GetGradientCurves();
	UE_API const TArray<TObjectPtr<UCurveLinearColor>>& GetGradientCurves() const;

	UPROPERTY(VisibleAnywhere, Instanced, Category = "Curves", meta = (ShowOnlyInnerProperties))
	TObjectPtr<UCurveLinearColorAtlasEditorOnlyData> EditorOnlyData;

private:
	// Loads the curves of atlases saved before they moved into EditorOnlyData; Serialize moves them there
	UPROPERTY()
	TArray<TObjectPtr<UCurveLinearColor>> GradientCurves_DEPRECATED;

public:
#endif

	UE_DEPRECATED(6.0, "Use GetEditorCurveIndex. Cooked games have no curves, so this finds no curve outside the editor.")
	UE_API bool GetCurveIndex(UCurveLinearColor* InCurve, int32& Index);

	UE_DEPRECATED(6.0, "Use GetEditorCurvePosition. Cooked games have no curves, so this finds no curve outside the editor.")
	UFUNCTION(BlueprintCallable, Category = "Math|Curves", meta = (DeprecatedFunction, DeprecationMessage = "Use Get Editor Curve Position in editor-only Blueprints. Cooked games have no curves, so this finds no curve in a cooked game."))
	UE_API bool GetCurvePosition(UCurveLinearColor* InCurve, float& Position);
};

/**
 * The gradient curves of an atlas. Optional, so cooks with -editoroptional write it to the package's optional segment, which
 * cooked editors such as UEFN load and cooked games never do: a game doesn't load the curves, and UEFN still finds a curve's row.
 */
UCLASS(Optional, Within=CurveLinearColorAtlas, MinimalAPI, ScriptPackage=Engine)
class UCurveLinearColorAtlasEditorOnlyData : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Curves")
	TArray<TObjectPtr<UCurveLinearColor>> GradientCurves;

	//~ Begin UObject Interface.
	virtual void Serialize(FArchive& Ar) override;
#if WITH_EDITOR
	/** Forwards to the atlas, which rebakes its texture when the curves change. */
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif
	//~ End UObject Interface.
};

#undef UE_API
