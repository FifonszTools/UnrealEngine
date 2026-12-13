// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Set.h"
#include "CoreTypes.h"

class UMaterialExpression;

#if WITH_EDITOR

#define UE_API MATERIALBUILD_API

namespace UE::Materials
{
	/**
	 * Whether an input of Expression leads, directly or through other expressions, back to an expression on the path that
	 * reached it. With bStopOnFunctionCall the walk doesn't enter material function calls and attribute layers, whose
	 * inputs are strongly typed. Attribute layers are Engine's, so the material build engine host's IsMaterialFunctionBoundary
	 * tells which expressions those are.
	 */
	bool ContainsInputLoop(UMaterialExpression& Expression, bool bStopOnFunctionCall = true);

	/**
	 * The same, sharing VisitedExpressions between calls so that several expressions can be checked at once: an expression
	 * already in the set returns false, and every expression the walk reaches is added to it.
	 */
	UE_API bool ContainsInputLoop(UMaterialExpression& Expression, TSet<UMaterialExpression*>& VisitedExpressions, bool bStopOnFunctionCall = true);
}

#undef UE_API

#endif // WITH_EDITOR
