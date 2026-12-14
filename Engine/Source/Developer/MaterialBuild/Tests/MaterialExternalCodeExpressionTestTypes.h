// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR
#include "Materials/MaterialExpressionExternalCodeBase.h"
#endif

#include "MaterialExternalCodeExpressionTestTypes.generated.h"

#if WITH_EDITOR

/**
 * An external code expression for the MaterialBuild tests, which don't link Engine and so have none of Engine's subclasses. The
 * tests set its identifiers and outputs on each object. MaterialBuild.Build.cs keeps Tests/ out of MaterialBuild itself, so this
 * class exists only in the tests.
 */
UCLASS()
class UMaterialBuildTestExternalCodeExpression : public UMaterialExpressionExternalCodeBase
{
	GENERATED_BODY()
};

/** A second external code expression class, so the tests can name two classes in a material's cached data. */
UCLASS()
class UMaterialBuildTestOtherExternalCodeExpression : public UMaterialExpressionExternalCodeBase
{
	GENERATED_BODY()
};

#endif // WITH_EDITOR
