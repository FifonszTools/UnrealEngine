// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"

#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The attributes of an expression and of a local definition in a body

struct FDefinition;
struct FTypeExpression;

// As AnalyzeAttributes of the attributes of Attributed, a `return` or a `break` that is the node Node of the tree, and
// DeferredValidateAndPropagateAttributes of them as those of an expression (LSA:11989-11996, 12144-12150): what they
// report, and the node has the class of each. False if not handled.
[[nodiscard]] bool AnalyzeExpressionAttributes(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Attributed, int32 Node);

// As AnalyzeAttributes of the attributes of Identifier, which means a function or functions with one name, and
// DeferredValidateAndPropagateAttributes of them as those of an identifier (LSA:13104-13123, 13904-13907): what they
// report. bOutConstructor: one is `constructor`. False if not handled.
[[nodiscard]] bool AnalyzeFunctionIdentifierAttributes(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, bool& bOutConstructor);

// As the access specifiers and attributes tasks of AnalyzeDataDefinition (LSA:22044-22292), of a local, Declaration, of
// the function or the control scope the analysis is in: the attributes of its name Identifier, of its definition and of
// its `var` Var, which is null of a local that is none. TypeExpression: its type as written. False if not handled.
[[nodiscard]] bool AnalyzeLocalDefinitionAttributes(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const VerseInc::CExprIdentifierUnresolved& Identifier,
	const VerseInc::CExprVar* Var, const FDefinition& Declaration, const FTypeExpression& TypeExpression);

// As the access specifiers task of AnalyzeFunctionDefinition (LSA:10141-10164), of a function written in a body: the
// attributes of its name Identifier. bOutPublic: its level is `public`. bOutAccessLevel: it has an access level attribute.
// False if not handled.
[[nodiscard]] bool AnalyzeLocalFunctionAttributes(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const VerseInc::CExprIdentifierUnresolved& Identifier,
	bool& bOutPublic, bool& bOutAccessLevel);
