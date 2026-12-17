// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"

#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// A definition in a body whose left side cannot be defined

// As the forms TryAnalyzeDefinitionLhs takes as a definition (LSA:22888-22939): `id`, `var id`, `live id`, and each with
// `(..)` or `[..]` after it. False of any other left side and of none.
bool IsDefinitionLhsDefineable(const VerseInc::CExprDefinition& DefinitionNode);

// As AnalyzeDefinition of a definition whose left side is not of those forms, where the result is no qualifier
// (LSA:20914-20938): what it reports, and the error as OutNode. Nothing under the definition is analyzed. False if not
// handled.
[[nodiscard]] bool AnalyzeDefinitionLhsNotDefineable(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, int32& OutNode);

// As AnalyzeDefinition of a definition written directly in an attribute expression, whose left side is of those forms
// (LSA:21279-21292): what it reports, and the error as OutNode. Nothing under the definition is analyzed. False if not
// handled.
[[nodiscard]] bool AnalyzeDefinitionInAttribute(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, int32& OutNode);
