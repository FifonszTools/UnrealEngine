// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Misc/Guid.h"
#include "UObject/ObjectMacros.h"
#include "MaterialValueType.h"
#include "MaterialCache/MaterialCacheVirtualTextureTag.h"
#if WITH_EDITOR
#include "MaterialExpressionIO.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#endif
#include "MaterialExpressionMaterialCache.generated.h"

#define UE_API ENGINE_API

enum ETextureMipValueMode : int;

UENUM()
enum class EMaterialCacheSampleMode : uint8
{
	/** Not a sample */
	None,

	/** Sample at an authored UV coordinate */
	UV,

	/** Sample at an absolute world position, resolved to a UV through a volumetric field */
	Position,
};

UENUM()
enum class EMaterialCacheSampleSource : uint8
{
	/** A field named as a material parameter */
	Field,

	/** The field belonging to a primitive, defaulting to the one being shaded */
	Primitive,

	/** A tag offset supplied directly */
	TagOffset,
};

UENUM()
enum class EMaterialCacheFieldBindMode : uint8
{
	/** The field named on the Field pin */
	Parameter,

	/** The field the scene resolved for this primitive */
	Auto,

	/** The field covering the sampled position, looked up in the scene's global field grid */
	Global,
};

#if WITH_EDITOR
USTRUCT()
struct FMaterialExpressionMaterialCacheAttribute
{
	GENERATED_BODY()

	/** Decorated name for printing */
	UPROPERTY()
	FString Decoration;

	/** EMaterialValueType, u64 for serialization */
	UPROPERTY()
	uint64 ValueType = 0;

	/** Bindable input */
	UPROPERTY()
	FExpressionInput Input;
};

UCLASS(collapsecategories, hidecategories = Object, MinimalAPI, meta = (DisplayName = "MaterialCache"))
class UMaterialExpressionMaterialCache : public UMaterialExpressionCustomOutput
{
	GENERATED_BODY()

public:
	/** How the sample resolves its coordinate */
	UPROPERTY(EditAnywhere, Category=MaterialAttributes)
	EMaterialCacheSampleMode SampleMode = EMaterialCacheSampleMode::None;

	/** Where the source comes from */
	UPROPERTY(EditAnywhere, Category=MaterialAttributes, meta = (EditCondition = "SampleMode != EMaterialCacheSampleMode::None"))
	EMaterialCacheSampleSource SampleSource = EMaterialCacheSampleSource::Primitive;

	/** Where the field comes from when the source is Field */
	UPROPERTY(EditAnywhere, Category=MaterialAttributes, meta = (DisplayName = "Bind Mode", EditCondition = "SampleMode != EMaterialCacheSampleMode::None && SampleSource == EMaterialCacheSampleSource::Field"))
	EMaterialCacheFieldBindMode BindMode = EMaterialCacheFieldBindMode::Parameter;

	/** Reconstruct the trilinear address in the shader rather than through the texture unit */
	UPROPERTY(EditAnywhere, Category=MaterialAttributes, meta = (DisplayName = "Analytic Field Sample", EditCondition = "SampleMode == EMaterialCacheSampleMode::Position"))
	bool bAnalyticField = false;

	/** Surface distance reported where the field has no brick */
	UPROPERTY(EditAnywhere, Category=MaterialAttributes, meta = (DisplayName = "Surface Distance Fallback", EditCondition = "SampleMode == EMaterialCacheSampleMode::Position"))
	float SurfaceDistanceFallback = 1024.0f;

	/** How the mip level of the cache lookup is chosen */
	UPROPERTY(EditAnywhere, Category=MaterialAttributes, meta = (EditCondition = "SampleMode != EMaterialCacheSampleMode::None"))
	TEnumAsByte<ETextureMipValueMode> MipValueMode;

	/** Only used if Mip Value is not connected, when MipValueMode is MipLevel or MipBias */
	UPROPERTY(EditAnywhere, Category=MaterialAttributes)
	int32 ConstMipValue = 0;

	/** Optional, the tag of the cache to read/write */
	UPROPERTY(EditAnywhere, Category=MaterialAttributes)
	TObjectPtr<UMaterialCacheVirtualTextureTag> Tag;

	/** All attributes of this expression */
	UPROPERTY()
	TArray<FMaterialExpressionMaterialCacheAttribute> Attributes;

	/** The field to sample, from a MaterialCacheFieldParameter node */
	UPROPERTY(meta = (RequiredInput = "false"))
	FExpressionInput Field;

	/** Optional, the primitive whose field to sample */
	UPROPERTY(meta = (RequiredInput = "false"))
	FExpressionInput PrimitiveId;

	/** The material cache tag offset naming the field */
	UPROPERTY(meta = (RequiredInput = "false"))
	FExpressionInput TagOffset;

	/** Optional, UV coordinate to sample on */
	UPROPERTY(meta = (RequiredInput = "false"))
	FExpressionInput UV;

	/** Optional, absolute world position to sample the volumetric field at */
	UPROPERTY(meta = (RequiredInput = "false"))
	FExpressionInput Position;

	/** Meaning depends on MipValueMode, a single unit is one mip level */
	UPROPERTY(meta = (RequiredInput = "false", ToolTip = "Defaults to the constant Mip Value if not specified"))
	FExpressionInput MipValue;

	/** Coordinate derivative over the X axis */
	UPROPERTY(meta = (RequiredInput = "true", ToolTip = "Coordinates derivative over the X axis"))
	FExpressionInput CoordinatesDX;

	/** Coordinate derivative over the Y axis */
	UPROPERTY(meta = (RequiredInput = "true", ToolTip = "Coordinates derivative over the Y axis"))
	FExpressionInput CoordinatesDY;

	virtual FString GetFunctionName() const override { return TEXT("GetMaterialCache"); }
	virtual FString GetDisplayName() const override { return TEXT("MaterialCache"); }
	virtual bool IsAllowedIn(const UObject* MaterialOrFunction) const override;

	bool IsSample() const
	{
		return SampleMode != EMaterialCacheSampleMode::None;
	}

	UMaterialExpressionMaterialCache(const FObjectInitializer& ObjectInitializer);

	void ConstructFromTag();
	void ConstructLayout();
	void ConstructOutputs();

	UE_API void RefreshFromTag();

	virtual void Build(FMaterialEmitter& Em) override;
	virtual int32 Compile(class FMaterialCompiler* Compiler, int32 OutputIndex) override;
	virtual void GetCaption(TArray<FString>& OutCaptions) const override;
	virtual void AnalyzeCachedData(IMaterialCachedExpressionAnalysis& Analysis) override;
	virtual void GetExpressionToolTip(TArray<FString>& OutToolTip) override;
	virtual EShaderFrequency GetShaderFrequency(uint32 OutputIndex) override;
	virtual EMaterialValueType GetInputValueType(int32 InputIndex) override;
	virtual EMaterialValueType GetOutputValueType(int32 OutputIndex) override;
	virtual FExpressionInput* GetInput(int32 InputIndex) override;
	virtual bool IsInputConnectionRequired(int32 InputIndex) const override;
	virtual bool IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard) override;
	virtual FName GetInputName(int32 InputIndex) const override;
	virtual int32 GetNumOutputs() const override;
	virtual int32 GetMaxOutputs() const override;
	virtual TArray<FExpressionOutput>& GetOutputs() override;
	virtual bool AllowMultipleCustomOutputs() override;
	virtual bool CanEditChange(const FProperty* InProperty) const override;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	virtual void PostLoad() override;

private:
	enum class ESampleInput : uint8
	{
		None,
		Source,
		Coordinate,
		MipValue,
		CoordinateDX,
		CoordinateDY,
	};

	int32 CompileMipValue0(FMaterialCompiler* Compiler);
	int32 CompileMipValue1(FMaterialCompiler* Compiler);
	bool HasGeometricNormalOutput() const;
	ESampleInput GetSampleInput(int32 InputIndex) const;
	uint32 GetPackedAttributeIndex(FName Name) const;
	int32 GetWriteInputAttributeIndex(int32 InputIndex) const;

	/** Attributes in declaration order, with their names resolved */
	TArray<FMaterialCacheAttributeDecl> TagAttributes;
	
	/** Packed attribute layout */
	FMaterialCacheTagLayout TagLayout;
};
#endif // WITH_EDITOR

#undef UE_API
