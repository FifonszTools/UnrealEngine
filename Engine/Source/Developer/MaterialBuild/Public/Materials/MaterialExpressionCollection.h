// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"

#include "MaterialExpressionCollection.generated.h"

#define UE_API MATERIALBUILD_API

class UMaterialExpression;
class UMaterialExpressionComment;

/** The expressions and comments of a material or material function graph, as the material editor shows them. */
USTRUCT(ScriptPackage=Engine)
struct FMaterialExpressionCollection
{
	GENERATED_BODY()

	UE_API void AddExpression(UMaterialExpression* InExpression);
	UE_API void RemoveExpression(UMaterialExpression* InExpression);
	UE_API void AddComment(UMaterialExpressionComment* InExpression);
	UE_API void RemoveComment(UMaterialExpressionComment* InExpression);
	UE_API void Empty();

	/** Array of material expressions, excluding Comments.  Used by the material editor. */
	UPROPERTY()
	TArray<TObjectPtr<UMaterialExpression>> Expressions;

	/** Array of comments associated with this material; viewed in the material editor. */
	UPROPERTY()
	TArray<TObjectPtr<UMaterialExpressionComment>> EditorComments;

	/** The execution begin expression, if material is using an exec wire */
	UPROPERTY()
	TObjectPtr<UMaterialExpression> ExpressionExecBegin = nullptr;

	UPROPERTY()
	TObjectPtr<UMaterialExpression> ExpressionExecEnd = nullptr;
};

#undef UE_API
