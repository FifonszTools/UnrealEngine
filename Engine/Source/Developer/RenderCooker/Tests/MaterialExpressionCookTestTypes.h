// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/MaterialExpression.h"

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

#endif // WITH_TESTS
