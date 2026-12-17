// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

enum class EDataAccessorsKind : uint8
{
	// Something the accessors are found or checked with is not handled
	NotHandled,

	// As no _OptionalAccessors, where FindAccessorFunctions finds none: the task of the definition's attributes goes on
	None,

	// As no _OptionalAccessors, where AnalyzeAccessorFunctions reports: the task of the definition's attributes ends
	Invalid,

	// As _OptionalAccessors
	Valid,
};
NESS_REFLECT_ENUM(, EDataAccessorsKind, NotHandled, None, Invalid, Valid);

// An entry of SClassVarAccessorFunctions::Getters, Setters or Removers
struct FDataAccessor
{
	static constexpr bool bUsesPackedSerializer = true;

	int32 NumParams = 0;
	TQueryHandle<FDefinition> Function;
};
NESS_REFLECT_STRUCT(, FDataAccessor, void, NumParams, Function);

// As CDataDefinition::_OptionalAccessors
struct FDataAccessors
{
	static constexpr bool bUsesPackedSerializer = true;

	EDataAccessorsKind Kind = EDataAccessorsKind::NotHandled;

	// Where Valid: in the order the legacy compiler's maps have them
	TOffsetArray<FDataAccessor> Getters;
	TOffsetArray<FDataAccessor> Setters;
	TOffsetArray<FDataAccessor> Removers;

	// Where Valid or Invalid: the functions CheckAccessors marks with _bIsAccessorOfSomeClassVar, each the getter, the
	// setter or the remover of the number of parameters a level of the type requires
	TOffsetArray<TQueryHandle<FDefinition>> ClassVarAccessors;
};
NESS_REFLECT_STRUCT(, FDataAccessors, void, Kind, Getters, Setters, Removers, ClassVarAccessors);

// The accessors of Definition, a data member of Project: the functions `getter(..)`, `setter(..)` and `remover(..)` among
// the specifiers of its name take, as FindAccessorFunctions and AnalyzeAccessorFunctions of the legacy compiler find and
// check them (LSA:10843-11471). What the two report is its glitch list.
void DataAccessorsQuery(IQueryContext& Context, TOutputHandle<FDataAccessors> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// What DataAccessorsQuery says of Definition. None, with no question, of a definition with no call among the specifiers of
// its name, and of one that is no data definition of a module or of a class, struct or interface, which has no accessors
// and reports here what it does of them.
EDataAccessorsKind GetDataAccessorsKind(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition);

// A data member of a class, struct or interface that has a call among the specifiers of its name
struct FAccessorVar
{
	static constexpr bool bUsesPackedSerializer = true;

	// The definition of the class: of the class of a parametric type the function's
	TQueryHandle<FDefinition> Class;
	TQueryHandle<FDefinition> Var;
};
NESS_REFLECT_STRUCT(, FAccessorVar, void, Class, Var);

struct FProjectAccessorVars
{
	static constexpr bool bUsesPackedSerializer = true;

	// In the order of the modules of the project, and of one class in the order of its source
	TOffsetArray<FAccessorVar> Vars;
};
NESS_REFLECT_STRUCT(, FProjectAccessorVars, void, Vars);

// Each data member of a class, struct or interface of Project that may have accessors: from the syntax of the bodies alone
void ProjectAccessorVarsQuery(IQueryContext& Context, TOutputHandle<FProjectAccessorVars> OutHandle, TQueryHandle<FDesugaredProject> Project);

enum class EAccessorOfClassVar : uint8
{
	// The accessors are not handled of a `var` of the class the function is in or of a class that inherits from it, or
	// what such a class inherits is not
	NotHandled,
	No,
	Yes,
};
NESS_REFLECT_ENUM(, EAccessorOfClassVar, NotHandled, No, Yes);

struct FAccessorOfClassVar
{
	static constexpr bool bUsesPackedSerializer = true;

	EAccessorOfClassVar Kind = EAccessorOfClassVar::NotHandled;
};
NESS_REFLECT_STRUCT(, FAccessorOfClassVar, void, Kind);

// As CFunction::_bIsAccessorOfSomeClassVar of Function, a function of Project: whether a `var` of a class of Project has it
// among its ClassVarAccessors. Its content changes only when that answer does.
void AccessorOfClassVarQuery(IQueryContext& Context, TOutputHandle<FAccessorOfClassVar> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Function);
