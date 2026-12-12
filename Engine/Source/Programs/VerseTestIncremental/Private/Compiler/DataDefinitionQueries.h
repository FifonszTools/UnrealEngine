// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "HAL/Platform.h"

enum class EDataDefinitionTypeKind : uint8
{
	// A form that is not analyzed yet, or a definition whose type is an error. Nothing is reported for either.
	NotHandled,

	HasType,
};
NESS_REFLECT_ENUM(, EDataDefinitionTypeKind, NotHandled, HasType);

// The type of a data definition
struct FDataDefinitionType
{
	EDataDefinitionTypeKind Kind = EDataDefinitionTypeKind::NotHandled;

	// As CDataDefinition::_NegativeType and GetType of the legacy compiler. Null unless HasType.
	// Of a `var` they are pointer types. Else the positive type is also the result type of the definition and of its element.
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;

	// What the value domain denotes, as TypeExpressionQuery outputs it. Null if there is no value domain.
	TQueryHandle<FTypeExpression> ValueDomain;

	// TODO: the effects of the value domain (CDataDefinition::SetValueDomainEffects).
};
NESS_REFLECT_STRUCT(, FDataDefinitionType, void, Kind, NegativeType, PositiveType, ValueDomain);

// The type of Definition, a data definition of a module of Project. A data member of a class is not handled.
// So far only one with a value domain that is not `live`.
void DataDefinitionTypeQuery(IQueryContext& Context, TOutputHandle<FDataDefinitionType> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

enum class EDataDefinitionValueKind : uint8
{
	// A form that is not analyzed yet. Nothing is reported.
	NotHandled,

	// The value is an error, or there is none. The query reported it: a reader reports nothing more of the value.
	// As a CExprError in place of the value in the legacy compiler.
	Error,

	NumberLiteral,
};
NESS_REFLECT_ENUM(, EDataDefinitionValueKind, NotHandled, Error, NumberLiteral);

// The value a data definition is initialized with
struct FDataDefinitionValue
{
	EDataDefinitionValueKind Kind = EDataDefinitionValueKind::NotHandled;

	// Of a NumberLiteral, as CExprNumber of the legacy compiler
	bool bFloat = false;
	int64 IntValue = 0;
	double FloatValue = 0.0;

	// The value's own type, `type{10}` for `10`, before the definition's type is applied to it. Null unless NumberLiteral.
	TQueryHandle<FType> Type;

	// TODO: a typed tree, once a value is more than one literal.
};
NESS_REFLECT_STRUCT(, FDataDefinitionValue, void, Kind, bFloat, IntValue, FloatValue, Type);

// The value Definition is initialized with, a data definition of a module.
// So far only a number literal, with or without a `-`, not `var` or `live`.
// Its glitches are the output's metadata, an FGlitchList: those of a number literal and that of a definition with no value.
void DataDefinitionValueQuery(IQueryContext& Context, TOutputHandle<FDataDefinitionValue> OutHandle, TQueryHandle<FDefinition> Definition);
