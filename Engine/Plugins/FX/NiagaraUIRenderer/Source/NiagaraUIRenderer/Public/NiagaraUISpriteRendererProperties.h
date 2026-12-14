// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraUIRendererProperties.h"
#include "NiagaraUISpriteRendererProperties.generated.h"

// Niagara Renderer for sprites in the UI (Slate / UMG)
UCLASS(EditInlineNew, meta=(DisplayName="UI Sprite Renderer", DevelopmentStatus=Experimental, PrioritizeCategories="Material Bindings SubUV Sorting"))
class UNiagaraUISpriteRendererProperties : public UNiagaraUIRendererProperties
{
	GENERATED_BODY()

public:
	UNiagaraUISpriteRendererProperties();

	//~ BEGIN: UNiagaraRendererProperties interface
	virtual void GetUsedMaterials(const FNiagaraEmitterInstance* EmitterInstance, TArray<UMaterialInterface*>& OutMaterials) const override;
	virtual void PostLoad() override;
#if WITH_EDITORONLY_DATA
	virtual void GetRendererWidgets(const FNiagaraEmitterInstance* InEmitter, TArray<TSharedPtr<SWidget>>& OutWidgets, TSharedPtr<FAssetThumbnailPool> InThumbnailPool) const override;
	virtual void GetRendererTooltipWidgets(const FNiagaraEmitterInstance* InEmitter, TArray<TSharedPtr<SWidget>>& OutWidgets, TSharedPtr<FAssetThumbnailPool> InThumbnailPool) const override;
	virtual void GetRendererFeedback(const FVersionedNiagaraEmitter& InEmitter, TArray<FNiagaraRendererFeedback>& OutErrors, TArray<FNiagaraRendererFeedback>& OutWarnings, TArray<FNiagaraRendererFeedback>& OutInfo) const override;
#endif
	virtual void CacheFromCompiledData(const FNiagaraDataSetCompiledData* CompiledData) override;
	//~ END: UNiagaraRendererProperties interface

	//~ BEGIN: UNiagaraUIRendererProperties interface
	virtual FNiagaraUIRendererRenderData* CreateRenderData(const FNiagaraEmitterInstance& EmitterInstance) const override;
	virtual void ExecuteRender(const FNiagaraUIRenderContext& RenderContext, const FNiagaraUIRendererRenderData& RendererRenderData) const override;
	virtual void InitBindings() override;
	//~ END: UNiagaraUIRendererProperties interface

public:
	UPROPERTY(EditAnywhere, Category="Material")//, meta=(RequiredAssetDataTags="MaterialDomain=UI"))
	TObjectPtr<UMaterialInterface> Material;

	/** Which way the top of the texture points on screen. Velocity and custom alignment use the vector's direction after mapping it onto the screen plane, and fall back to unaligned when that is zero. Automatic uses custom alignment when Sprite Alignment is bound to an attribute. */
	UPROPERTY(EditAnywhere, Category="Sprite Rendering")
	ENiagaraSpriteAlignment Alignment = ENiagaraSpriteAlignment::Automatic;

	/** Where the particle position sits on the sprite, in UV space: (0,0) is the top left of the texture, (0.5,0.5) the centre. Rotation and alignment turn around this point. */
	UPROPERTY(EditAnywhere, Category="Sprite Rendering", meta=(DisplayName="Default Pivot in UV Space"))
	FVector2f PivotInUVSpace = FVector2f(0.5f, 0.5f);

	UPROPERTY(EditAnywhere, Category="SubUV", meta=(ClampMin="1"))
	FVector2f SubImageSize = FVector2f(1.0f, 1.0f);

	//UPROPERTY(EditAnywhere, Category="SubUV", meta=(DisplayName="Sub UV Blending Enabled"))
	//bool bSubImageBlend = false;

	UPROPERTY(EditAnywhere, Category="Sorting And Visibility")
	ENiagaraSortMode SortMode = ENiagaraSortMode::None;

	/** If a render visibility tag is present, particles whose tag matches this value will be visible in this renderer. */
	UPROPERTY(EditAnywhere, Category = "Sorting And Visibility")
	uint32 RendererVisibility = 0;

	UPROPERTY(EditAnywhere, Category="Bindings")
	FNiagaraVariableAttributeBinding PositionBinding;

	UPROPERTY(EditAnywhere, Category="Bindings")
	FNiagaraVariableAttributeBinding ColorBinding;

	UPROPERTY(EditAnywhere, Category="Bindings")
	FNiagaraVariableAttributeBinding SpriteSizeBinding;

	UPROPERTY(EditAnywhere, Category="Bindings")
	FNiagaraVariableAttributeBinding SpriteRotationBinding;

	UPROPERTY(EditAnywhere, Category="Bindings")
	FNiagaraVariableAttributeBinding SpriteAlignmentBinding;

	UPROPERTY(EditAnywhere, Category="Bindings")
	FNiagaraVariableAttributeBinding VelocityBinding;

	UPROPERTY(EditAnywhere, Category="Bindings")
	FNiagaraVariableAttributeBinding SubImageIndexBinding;

	// Packed into TexCoord[1] / TexCoord[2]
	UPROPERTY(EditAnywhere, Category="Bindings")
	FNiagaraVariableAttributeBinding DynamicMaterialParameterBinding;

	UPROPERTY(EditAnywhere, Category = "Bindings")
	FNiagaraVariableAttributeBinding CustomSortingBinding;

	UPROPERTY(EditAnywhere, Category = "Bindings")
	FNiagaraVariableAttributeBinding RendererVisibilityTagBinding;

private:
	FNiagaraDataSetAccessor<FNiagaraPosition>	PositionDataSetAccessor;
	FNiagaraDataSetAccessor<FLinearColor>		ColorDataSetAccessor;
	FNiagaraDataSetAccessor<FVector2f>			SpriteSizeDataSetAccessor;
	FNiagaraDataSetAccessor<float>				SpriteRotationDataSetAccessor;
	FNiagaraDataSetAccessor<FVector3f>			SpriteAlignmentDataSetAccessor;
	FNiagaraDataSetAccessor<FVector3f>			VelocityDataSetAccessor;
	FNiagaraDataSetAccessor<float>				SubImageIndexDataSetAccessor;
	FNiagaraDataSetAccessor<FVector4f>			DynamicMaterialParameterDataSetAccessor;
	FNiagaraDataSetAccessor<float>				CustomSortingDataSetAccessor;
	FNiagaraDataSetAccessor<int32>				RendererVisibilityTagDataSetAccessor;
};
