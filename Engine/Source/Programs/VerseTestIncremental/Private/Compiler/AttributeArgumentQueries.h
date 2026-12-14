// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FExpressionAnalysis;

enum class EAttributeArgumentsKind : uint8
{
	// A form that is not analyzed yet. Nothing is reported, and there is no tree.
	NotHandled,

	// Expression is the tree. A part of it that is an error is a CExprError in it, which the query reported.
	Analyzed,
};
NESS_REFLECT_ENUM(, EAttributeArgumentsKind, NotHandled, Analyzed);

// An attribute with arguments
struct FAttributeArguments
{
	EAttributeArgumentsKind Kind = EAttributeArgumentsKind::NotHandled;

	// As SAttribute::_Expression after analysis
	FAnalyzedExpression Expression;
};
NESS_REFLECT_STRUCT(, FAttributeArguments, void, Kind, Expression);

// The expression of Attribute, an attribute with arguments written where Scope is the scope its names are looked up from, as
// AnalyzeAttributes of the legacy analyzer leaves it (LSA:11016-11067): analyzed as any expression whose result is used as
// an attribute, with the effects of compile time, no Self and no data member.
// EnclosingDefinition: as FExpressionAnalysis has it.
// So far a macro call that is no built-in macro, in a module or snippet scope: the archetype of a class of the source,
// `@c{Member := Value}`, or the error a macro call of another name is.
// Its glitches are the output's metadata, an FGlitchList: those of the name, of the archetype and of its arguments, and 9005
// of a value an attribute may not have. What is reported of the class where the attribute is, is of the query that
// validates the attributes (AttributeValidationQueries.h), which is the one query that asks this one.
// No query of the attributes of a definition, of its access level or of a lookup asks it.
void AttributeArgumentsQuery(IQueryContext& Context, TOutputHandle<FAttributeArguments> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FScope> Scope, SAstNodeRef Attribute,
	TQueryHandle<FDefinition> EnclosingDefinition);

// As MaybeAppendUnsupportedAttributeValueErrors (LSA:19291-19380) of Value, a node of the tree. False if not handled.
[[nodiscard]] bool MaybeAppendUnsupportedAttributeValueErrors(FExpressionAnalysis& Analysis, int32 Value);
