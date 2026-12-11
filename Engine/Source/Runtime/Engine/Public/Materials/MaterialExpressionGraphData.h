// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"

#if WITH_EDITOR
#include "Materials/MaterialExpression.h"
#endif

#include "MaterialExpressionGraphData.generated.h"

class UEdGraphNode;

#if WITH_EDITOR

/**
 * The material editor's graph node for a UMaterialExpression. It lives in Engine, next to UEdGraphNode, so the expression
 * class itself doesn't need the graph types.
 */
UPARTIAL(UMaterialExpression)
struct FMaterialExpressionGraphData
{
	GENERATED_BODY()

	// WITH_EDITOR implies it. UHT reads it to keep the property editor-only, like the expression's other editor data
#if WITH_EDITORONLY_DATA
	/** The node that shows the expression in the material editor graph, or null when no graph is open. */
	UPROPERTY(transient)
	TObjectPtr<UEdGraphNode> GraphNode;
#endif // WITH_EDITORONLY_DATA
};

#endif // WITH_EDITOR
