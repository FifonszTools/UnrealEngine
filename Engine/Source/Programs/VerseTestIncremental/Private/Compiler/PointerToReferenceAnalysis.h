// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"

#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// As AnalyzePointerToReference (LSA:15594-15632) of PointerToReference, an `X^` that is written: the operand is analyzed,
// and what is no pointer is ErrSemantic_ExpectedPointerType. False if not handled.
[[nodiscard]] bool AnalyzePointerToReference(FExpressionAnalysis& Analysis, const VerseInc::CExprPointerToReference& PointerToReference, const FExprCtx& ExprCtx, int32& OutNode);
