// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// The types that are of a definition. Apart from TypeQueries.h, which the headers of the definitions include.

// The definition a type is of: a member of the source, or a built-in definition. Only the handle of the one it is is set.
// TODO: the definition's handle alone, which a built-in definition has too (TQueryHandle<FDefinition>), when a query makes a
// type of a handle a lookup gave it. SuperTypesQuery has the handle of a super class, of a built-in class the one a lookup
// gives of it (FindLookupDefinition).
struct FTypeDefinition
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDefinition> Declaration;
	TQueryHandle<FBuiltInDefinition> BuiltIn;

	// Of the class of a parametric type, a definition in the function Declaration: its name, as GetFunctionBodyMacroName gives it
	FOffsetString ClassName;

	bool operator==(const FTypeDefinition& Other) const
	{
		return Declaration == Other.Declaration && BuiltIn == Other.BuiltIn && ClassName == Other.ClassName;
	}
};
NESS_REFLECT_STRUCT(, FTypeDefinition, void, Declaration, BuiltIn, ClassName);

// As CClass of the legacy compiler: a class, a struct or an interface.
// The legacy compiler has two objects for one class, the negative one of which points to the positive one. Here bNegative tells them apart.
struct FClassType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Class;

	FClassType() { Kind = StaticKind; }

	FTypeDefinition Definition;
	bool bNegative = false;

	// Of an instance of a parametric class, what its type variables are. Of the negative class, those of the positive one.
	TOffsetArray<FTypeVariableSubstitution> TypeVariableSubstitutions;
};
NESS_REFLECT_STRUCT(, FClassType, void, Kind, Definition, bNegative, TypeVariableSubstitutions);

// The struct of a type that its definition alone says: as CModule and CEnumeration of the legacy compiler, and the part of
// a union that is its definition
struct FDefinitionType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	FTypeDefinition Definition;
};
NESS_REFLECT_STRUCT(, FDefinitionType, void, Kind, Definition);

// As CUnion of the legacy compiler. A union of no function is its own negative type. Of a parametric union bNegative tells
// the two apart, as of a class.
struct FUnionType : FDefinitionType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FDefinitionType;

	static constexpr ETypeKind StaticKind = ETypeKind::Union;

	FUnionType() { Kind = StaticKind; }

	bool bNegative = false;

	// Of a parametric union and its instances, what its type variables are. Of the negative union, those of the positive one.
	TOffsetArray<FTypeVariableSubstitution> TypeVariableSubstitutions;
};
NESS_REFLECT_STRUCT(, FUnionType, void, Kind, Definition, bNegative, TypeVariableSubstitutions);

// As CAliasType of the legacy compiler: what a use of a type alias is. Not a normal type: see GetNormalType.
struct FAliasType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Alias;

	FAliasType() { Kind = StaticKind; }

	FTypeDefinition Definition;
	TQueryHandle<FType> AliasedType;
};
NESS_REFLECT_STRUCT(, FAliasType, void, Kind, Definition, AliasedType);

// As CFlowType of the legacy compiler, one that can still change: the name of slot Index of the table of flow types of the
// analysis of Owner (FFlowSlotTable), which has its child, constraints and edges. Not a normal type. Polarity is fixed.
// No type of the output of a query has one in it: the analysis that made it replaces it with its child when it ends.
struct FSlotType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Slot;

	FSlotType() { Kind = StaticKind; }

	// The node of the definition that owns the root the analysis is of
	SAstNodeRef Owner;
	int32 Index = 0;
	bool bNegative = false;
};
NESS_REFLECT_STRUCT(, FSlotType, void, Kind, Owner, Index, bNegative);

void ClassTypeQuery(IQueryContext& Context, TOutputHandle<FClassType> OutHandle, FTypeDefinition Definition, bool bNegative, FTypeVariableSubstitutionList TypeVariableSubstitutions);

void UnionTypeQuery(IQueryContext& Context, TOutputHandle<FUnionType> OutHandle, FTypeDefinition Definition, bool bNegative, FTypeVariableSubstitutionList TypeVariableSubstitutions);

// Kind is Module or Enumeration
void DefinitionTypeQuery(IQueryContext& Context, TOutputHandle<FDefinitionType> OutHandle, ETypeKind Kind, FTypeDefinition Definition);

// The type of the module of ModuleDefinition, a definition a lookup gives of a module: as the CModule
TQueryHandle<FType> GetModuleType(IQueryContext& Context, const TQueryHandle<FDefinition>& ModuleDefinition);

void AliasTypeQuery(IQueryContext& Context, TOutputHandle<FAliasType> OutHandle, FTypeDefinition Definition, TLazyQueryHandle<FType> AliasedType);

void SlotTypeQuery(IQueryContext& Context, TOutputHandle<FSlotType> OutHandle, SAstNodeRef Owner, int32 Index, bool bNegative);

// As "(/Verse.org/Verse:)int"
uLang::CUTF8String GetQualifiedName(const FTypeDefinition& Definition);
