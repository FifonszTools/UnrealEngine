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

struct FBuiltInTable;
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
	static constexpr bool bUsesPackedSerializer = true;

	EAttributeArgumentsKind Kind = EAttributeArgumentsKind::NotHandled;

	// As SAttribute::_Expression after analysis
	FAnalyzedExpression Expression;

	// As GetAttributeType gives of the expression (LSA:10975-11014). Null of the unknown type.
	TQueryHandle<FType> Type;
};
NESS_REFLECT_STRUCT(, FAttributeArguments, void, Kind, Expression, Type);

// The expression of Attribute, an attribute with arguments written where Scope is the scope its names are looked up from, as
// AnalyzeAttributes of the legacy analyzer leaves it (LSA:11016-11067): analyzed as any expression whose result is used as
// an attribute, with the effects of compile time, no Self and no data member.
// EnclosingDefinition: as FExpressionAnalysis has it.
// So far, in a module or snippet scope, and in the scope of the function EnclosingDefinition for an attribute in its body
// that names no parameter and no type variable of it: a macro call but `scoped{..}`, as the archetype of a class,
// `@c{Member := Value}`, a built-in macro, or the error a macro call of another name is; a call, `@f(..)`; and a name with
// a context, `@m.a`, whose analysis is an error. A call of `getter`, of `setter` or of `remover` on a member of a class is
// analyzed from the scope of that class, the scope of EnclosingDefinition.
// Its glitches are the output's metadata, an FGlitchList: those of the name, of the archetype and of its arguments, 9005
// of a value an attribute may not have, and what GetAttributeType reports of an expression that has no type. What is
// reported of the class where the attribute is, is of the query that validates the attributes
// (AttributeValidationQueries.h). That query and DataAccessorsQuery ask this one: no query of the attributes of a
// definition, of its access level or of a lookup does.
void AttributeArgumentsQuery(IQueryContext& Context, TOutputHandle<FAttributeArguments> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FScope> Scope, SAstNodeRef Attribute,
	TQueryHandle<FDefinition> EnclosingDefinition);

// As MaybeAppendUnsupportedAttributeValueErrors (LSA:19804-19893) of Value, a node of the tree. False if not handled.
[[nodiscard]] bool MaybeAppendUnsupportedAttributeValueErrors(FExpressionAnalysis& Analysis, int32 Value);

// The class Type names, as CAttributable::IsAttributeClassImpl takes the class of a result type
// (LegacyAttributable.cpp:133-171): of a type of types the class its positive type is, else the class the type is. A
// built-in class is the definition a lookup gives of it. Null of a type that is no class, and of the instance of a
// parametric class.
TQueryHandle<FDefinition> GetAttributeTypeClass(const FBuiltInTable& Table, const TQueryHandle<FType>& Type);

// The class an attribute with arguments is, as IsAttributeClassImpl tells it by the result type of the analyzed
// expression. Null of one that is not analyzed, and as GetAttributeTypeClass.
TQueryHandle<FDefinition> GetAnalyzedAttributeClass(const FBuiltInTable& Table, const FAttributeArguments& Arguments);
