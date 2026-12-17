// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

namespace VerseInc
{
class CExprMacroCall;
}

// A union, `u := union{A:int, B:void}`, and its variants: as CUnion and CUnionVariant of the legacy compiler. A parametric
// union, `u(t:type) := union{A:t}`, is the union of a function with no return type: its definition is the function's.

// The union the definition Union of Project is, and its negative union: as CUnion::_Negative, which is the union itself but
// of a parametric union. Those of a parametric union are of its function's type variables, each of which is itself.
// False if not handled: a function whose signature is not.
bool GetUnionTypes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Union, TQueryHandle<FType>& OutNegativeType, TQueryHandle<FType>& OutPositiveType);

// Adds the variants of the union Type, whose macro is UnionMacro, in the order written: as AnalyzeMacroCall_Union makes them,
// one of each member of the form `Name : type`. TypeMembersQuery lists them with it.
void AddUnionVariants(IQueryContext& Context, const TQueryHandle<FDefinition>& Type, const VerseInc::CExprMacroCall& UnionMacro, TOffsetArray<FTypeMember>& OutMembers);

enum class EUnionVariantTypeKind : uint8
{
	// The value domain or the effects of the union are not handled
	NotHandled,

	HasType,
};
NESS_REFLECT_ENUM(, EUnionVariantTypeKind, NotHandled, HasType);

// The types of a variant of a union
struct FUnionVariantType
{
	static constexpr bool bUsesPackedSerializer = true;

	EUnionVariantTypeKind Kind = EUnionVariantTypeKind::NotHandled;

	// As _NegativeType and GetType of CUnionVariant::_PayloadField. Null unless HasType.
	TQueryHandle<FType> NegativePayloadType;
	TQueryHandle<FType> PositivePayloadType;

	// As CUnionVariant::_ConstructorType: the function from the payload to the union, which a use of the variant has as
	// its type. Null unless HasType.
	TQueryHandle<FType> ConstructorType;

	// What the value domain denotes, as TypeExpressionQuery outputs it
	TQueryHandle<FTypeExpression> ValueDomain;
};
NESS_REFLECT_STRUCT(, FUnionVariantType, void, Kind, NegativePayloadType, PositivePayloadType, ConstructorType, ValueDomain);

// The types of Variant, a variant of a union of Project: of its value domain, which is analyzed in the scope of the union.
// Its glitch list has a value domain that is no type. Those of the value domain itself are of the handle ValueDomain.
void UnionVariantTypeQuery(IQueryContext& Context, TOutputHandle<FUnionVariantType> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Variant);

// As CUnion::EUnionOpenness
enum class EUnionOpenness : uint8
{
	Closed,
	Open,

	// Both `open` and `closed`
	Invalid,

	// An attribute that may say `open` or `closed` is not handled
	NotHandled,
};
NESS_REFLECT_ENUM(, EUnionOpenness, Closed, Open, Invalid, NotHandled);

struct FUnionSpecifiers
{
	static constexpr bool bUsesPackedSerializer = true;

	// False of a definition the legacy compiler makes no union of, which has nothing else
	bool bUnion = false;

	// As CUnion::GetOpenness and IsPersistable
	EUnionOpenness Openness = EUnionOpenness::Closed;
	ESpecifier Persistable = ESpecifier::No;
};
NESS_REFLECT_STRUCT(, FUnionSpecifiers, void, bUnion, Openness, Persistable);

// What the specifiers of `union<..>` say of Union, the definition of one of Project. Its glitch list has what
// GetAccessLevelFromAttributes of the legacy compiler reports of them: they say no level of anything.
void UnionSpecifiersQuery(IQueryContext& Context, TOutputHandle<FUnionSpecifiers> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Union);

// The checks of Union, the definition of a union of Project. Its glitches are the metadata of its output, and nothing a union
// is reads it: SnippetGlitchesQuery alone asks. As AnalyzeMacroCall_Union of the legacy compiler:
// - a union with no member (3619); a member that is no `Name : type` (3546, 3540), one with a value (3502), attributes on
//   the name of a variant and on its definition (3604), and a variant with the name of one before it (3628)
// - what the effects of `union<..>` report (GetEffectsFromAttributes)
// - a native union (3502), more than one `open` or `closed` (3681), both of them (3604)
// - of a persistable union, each payload that cannot be required to be `persistable` (3662)
// Each of these is a part. A part that reads something that is not handled reports nothing and the output says not handled.
void UnionValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Union);
