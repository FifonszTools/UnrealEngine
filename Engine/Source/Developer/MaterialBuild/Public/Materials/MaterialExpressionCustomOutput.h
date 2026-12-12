// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "RHIDefinitions.h"
#include "Shader/ShaderTypes.h"
#include "Materials/MaterialExpression.h"
#include "MaterialExpressionCustomOutput.generated.h"

UCLASS(abstract, collapsecategories, hidecategories = Object, MinimalAPI, ScriptPackage = Engine)
class UMaterialExpressionCustomOutput : public UMaterialExpression
{
	GENERATED_BODY()

public:

	// Override to enable multiple outputs
	virtual int32 GetNumOutputs() const { return 1; };
	// Override to limit the maximum number of outputs
	virtual int32 GetMaxOutputs() const { return -1; };
	virtual FString GetFunctionName() const PURE_VIRTUAL(UMaterialExpressionCustomOutput::GetFunctionName, return TEXT("GetCustomOutput"););
	virtual FString GetDisplayName() const { return GetFunctionName(); }

#if WITH_EDITOR
	// Allow custom outputs to generate their own source code
	virtual bool HasCustomSourceOutput() { return false; }
	virtual bool AllowMultipleCustomOutputs() { return false; }
	virtual bool NeedsCustomOutputDefines() { return true; }
	virtual bool ShouldCompileBeforeAttributes() { return false; }
	virtual bool NeedsPreviousFrameEvaluation() { return false; }

	virtual EShaderFrequency GetShaderFrequency(uint32 OutputIndex) { return SF_Pixel; }
#endif // WITH_EDITOR
};



