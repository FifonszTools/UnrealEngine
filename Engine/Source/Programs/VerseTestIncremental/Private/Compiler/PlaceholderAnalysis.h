// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"

#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// As AnalyzePlaceholder (LSA:11881-11886) of Placeholder, a `stub{..}` in a body: ErrSemantic_Placeholder, and the node has the unknown
// type. False if not handled.
[[nodiscard]] bool AnalyzePlaceholder(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Placeholder, int32& OutNode);
