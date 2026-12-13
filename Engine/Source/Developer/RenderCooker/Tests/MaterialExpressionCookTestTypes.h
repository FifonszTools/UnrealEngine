// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/TextureCollection.h"
#include "MaterialCachedData.h"
#include "Materials/IMaterialCachedExpressionAnalysis.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialLayersFunctions.h"
#include "Materials/MaterialParameters.h"

#include "MaterialExpressionCookTestTypes.generated.h"

// An expression with two inputs, which MaterialCookScenarioTests.cpp saves and loads in a process without Engine. In
// /Script/Engine like the expression base. It lives in the tests module because module test builds compile MaterialBuild with
// WITH_TESTS=0. Only this tests module defines and loads it, so no other module needs Engine loaded with it.
#if WITH_TESTS

// Private keeps it out of the material editor's node list.
UCLASS(ScriptPackage=Engine, meta=(Private))
class UMaterialExpressionCookTestExpression : public UMaterialExpression
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FExpressionInput A;

	UPROPERTY()
	FExpressionInput B;
};

// A scalar parameter, which the analysis of a material's cached expression data lists like the parameter of Engine's
// parameter expressions.
UCLASS(ScriptPackage=Engine, meta=(Private))
class UMaterialExpressionCookTestParameter : public UMaterialExpression
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FName ParameterName;

	UPROPERTY()
	float DefaultValue = 0.0f;

#if WITH_EDITOR
	virtual FName GetParameterName() const override
	{
		return ParameterName;
	}

	virtual bool GetParameterValue(FMaterialParameterMetadata& OutMeta) const override
	{
		OutMeta.Value = DefaultValue;
		OutMeta.ExpressionGuid = MaterialExpressionGuid;
		return true;
	}
#endif // WITH_EDITOR
};

// An expression whose class tells the analysis of the cached expression data something: it adds its name to the dynamic
// parameter names.
UCLASS(ScriptPackage=Engine, meta=(Private))
class UMaterialExpressionCookTestAnalyzed : public UMaterialExpression
{
	GENERATED_BODY()

#if WITH_EDITOR
public:
	virtual void AnalyzeCachedData(IMaterialCachedExpressionAnalysis& Analysis) override
	{
		Super::AnalyzeCachedData(Analysis);
		Analysis.GetData().DynamicParameterNames.Add(TEXT("Analyzed"));
	}
#endif // WITH_EDITOR
};

// A subclass whose own analysis follows its base class's: it adds its name after the base's, and declares a scalar parameter.
UCLASS(ScriptPackage=Engine, meta=(Private))
class UMaterialExpressionCookTestAnalyzedChild : public UMaterialExpressionCookTestAnalyzed
{
	GENERATED_BODY()

#if WITH_EDITOR
public:
	virtual void AnalyzeCachedData(IMaterialCachedExpressionAnalysis& Analysis) override
	{
		Super::AnalyzeCachedData(Analysis);
		Analysis.GetData().DynamicParameterNames.Add(TEXT("AnalyzedChild"));

		FMaterialParameterMetadata Meta;
		Meta.Value = 1.5f;
		Analysis.AddParameter(FMaterialParameterInfo(TEXT("Declared"), Analysis.GetAssociation(), Analysis.GetParameterIndex()), Meta, *this);
	}
#endif // WITH_EDITOR
};

// An expression that tells the analysis of the cached expression data everything an expression can: shader tags, an
// equivalent expression, inner parameters of any kind, landscape layer names, an include file, the texture collection or
// textures it reads, a called function and the layer overrides.
UCLASS(ScriptPackage=Engine, meta=(Private))
class UMaterialExpressionCookTestAnalysisProbe : public UMaterialExpression
{
	GENERATED_BODY()

public:
	UPROPERTY()
	TArray<TObjectPtr<UMaterialExpression>> Equivalent;

	UPROPERTY()
	TObjectPtr<UMaterialFunctionInterface> CalledFunction;

	UPROPERTY()
	TObjectPtr<UTextureCollection> ReadTextureCollection;

	UPROPERTY()
	TArray<TObjectPtr<UObject>> ReadTextures;

	// Analyzes the analysis's layer overrides, as a material attribute layers expression does.
	UPROPERTY()
	bool bAnalyzeLayerOverrides = false;

	// Not reflected, so the test keeps the objects these name alive.
	TArray<TPair<FName, FMaterialParameterMetadata>> InnerParameters;

#if WITH_EDITOR
	virtual void GetShaderTags(TArray<FName>& ShaderTagsOut) override
	{
		ShaderTagsOut.Add(TEXT("ProbeTag"));
	}

	virtual TConstArrayView<TObjectPtr<UMaterialExpression>> GetEquivalentExpressions() const override
	{
		return Equivalent;
	}

	virtual void GetInnerParameters(TArray<TPair<FName, FMaterialParameterMetadata>>& OutParameters) const override
	{
		OutParameters.Append(InnerParameters);
	}

	virtual UTextureCollection* GetReferencedTextureCollection() const override
	{
		return ReadTextureCollection;
	}

	virtual bool CanReferenceTexture() const override
	{
		return !ReadTextures.IsEmpty();
	}

	virtual ReferencedTextureArray GetReferencedTextures() const override
	{
		ReferencedTextureArray Textures;
		for (UObject* ReadTexture : ReadTextures)
		{
			Textures.Add(ReadTexture);
		}
		return Textures;
	}

	virtual void GetLandscapeLayerNames(TArray<FName>& OutLayers) const override
	{
		OutLayers.AddUnique(TEXT("ProbeLayer"));
	}

	virtual void GetIncludeFilePaths(TSet<FString>& OutIncludeFilePaths) const override
	{
		OutIncludeFilePaths.Add(TEXT("/Engine/Private/MaterialCachedDataAnalysisTestsMissing.ush"));
	}

	virtual void AnalyzeCachedData(IMaterialCachedExpressionAnalysis& Analysis) override
	{
		Super::AnalyzeCachedData(Analysis);
		Analysis.AnalyzeFunction(CalledFunction);
		const FMaterialLayersFunctions* LayerOverrides = bAnalyzeLayerOverrides ? Analysis.GetLayerOverrides() : nullptr;
		if (LayerOverrides)
		{
			Analysis.AnalyzeLayerFunctions(*LayerOverrides);
		}
	}
#endif // WITH_EDITOR
};

// Stands in for a texture sample: the hash of its texture's compile-relevant state goes into the material's shader map id.
UCLASS(ScriptPackage=Engine, meta=(Private))
class UMaterialExpressionCookTestTextureState : public UMaterialExpression
{
	GENERATED_BODY()

public:
	UPROPERTY()
	uint64 TextureStateHash = 0;

#if WITH_EDITOR
	virtual uint64 GetTexturesForceMaterialRecompileHash() const override
	{
		return TextureStateHash;
	}
#endif // WITH_EDITOR
};

// A static switch parameter, which the material's shader map id lists unless an override makes it dynamic.
UCLASS(ScriptPackage=Engine, meta=(Private))
class UMaterialExpressionCookTestStaticSwitch : public UMaterialExpression
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FName ParameterName;

#if WITH_EDITOR
	virtual FName GetParameterName() const override
	{
		return ParameterName;
	}

	virtual bool GetParameterValue(FMaterialParameterMetadata& OutMeta) const override
	{
		OutMeta.Value = true;
		OutMeta.ExpressionGuid = MaterialExpressionGuid;
		return true;
	}
#endif // WITH_EDITOR
};

#endif // WITH_TESTS
