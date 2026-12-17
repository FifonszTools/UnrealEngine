// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "HAL/Platform.h"

enum class EDataDefinitionTypeKind : uint8
{
	// A form that is not analyzed yet, or one that is an error and has no type: what the query reports is its metadata
	NotHandled,

	HasType,
};
NESS_REFLECT_ENUM(, EDataDefinitionTypeKind, NotHandled, HasType);

// The type of a data definition
struct FDataDefinitionType
{
	static constexpr bool bUsesPackedSerializer = true;

	EDataDefinitionTypeKind Kind = EDataDefinitionTypeKind::NotHandled;

	// As CDataDefinition::_NegativeType and GetType of the legacy compiler. Null unless HasType.
	// Of a `var` and of live data they are pointer types. Else the positive type is also the result type of the definition
	// and of its element.
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;

	// What the value domain denotes, as TypeExpressionQuery outputs it. Null if there is no value domain.
	TQueryHandle<FTypeExpression> ValueDomain;

	// As CDataDefinition::ValueDomainEffects: those of a function that is the value domain, else none
	FEffectSet ValueDomainEffects;
};
NESS_REFLECT_STRUCT(, FDataDefinitionType, void, Kind, NegativeType, PositiveType, ValueDomain, ValueDomainEffects);

// As CDataDefinition::IsLive: `live` is on its left side, or its value domain is a function with `reads`
inline bool IsLive(const FDefinition& Declaration, const FDataDefinitionType& Type)
{
	return Declaration.bLive || Type.ValueDomainEffects[EVerseEffect::Reads];
}

// The type of Definition, a data definition of a module of Project or a data member of a class, struct or interface.
// Of a `var` and of `live` the types are pointer types, with no value domain those of a pointer that takes any value and
// gives none. Not handled: an extension field and a value domain that is not handled.
// Its glitches are the output's metadata, an FGlitchList: those of the value domain, and what AnalyzeDataDefinition of the
// legacy compiler reports of the form of the definition, of its scope and of its type: an extension field (3502), `live`
// in a class (3552) and in a module (3502), a `var` of a parametric interface (3502), a `var` or `live` with no value
// domain (3515), a data member with none (3547), and a function with `reads` as the value domain of data that is no
// `var` (3552).
void DataDefinitionTypeQuery(IQueryContext& Context, TOutputHandle<FDataDefinitionType> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

enum class EDataDefinitionValueKind : uint8
{
	// A form that is not analyzed yet. Nothing is reported, and there is no tree.
	NotHandled,

	// There is no value where one is needed. The query reported it, and there is no tree.
	Error,

	// Value is the tree. A part of the value that is an error is a CExprError in it, which the query reported.
	Analyzed,
};
NESS_REFLECT_ENUM(, EDataDefinitionValueKind, NotHandled, Error, Analyzed);

// The value a data definition is initialized with
struct FDataDefinitionValue
{
	static constexpr bool bUsesPackedSerializer = true;

	EDataDefinitionValueKind Kind = EDataDefinitionValueKind::NotHandled;

	// As CExprDefinition::Value after analysis: the value with the definition's type applied to it, of a `var` the pointer
	// that is made of that
	FAnalyzedExpression Value;
};
NESS_REFLECT_STRUCT(, FDataDefinitionValue, void, Kind, Value);

// The value Definition is initialized with, a data definition of a module of Project or a data member of a class, struct or
// interface. So far only a number literal, with or without a `-`, not `live`, in a package that is not external, of a
// definition whose type is handled.
// Its glitches are the output's metadata, an FGlitchList: those of the value, that of a value whose type the definition's
// does not take, and that of a definition of a module with no value.
// It reads the type of the definition, and of no other definition's value.
void DataDefinitionValueQuery(IQueryContext& Context, TOutputHandle<FDataDefinitionValue> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);
