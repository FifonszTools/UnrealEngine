// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MaterialCachedData.h"
#include "Materials/IMaterialCachedExpressionAnalysis.h"
#include "Materials/MaterialExpression.h"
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

#endif // WITH_TESTS
