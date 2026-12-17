// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/ArrayView.h"
#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// What the specifiers of a definition say of it, as the legacy compiler has it at the end of a compile: each is read from the
// analyzed attributes of DefinitionAttributesQuery.

enum class ESpecifier : uint8
{
	No,
	Yes,

	// An attribute that may say it, or a class it is inherited through, is not handled
	NotHandled,
};
NESS_REFLECT_ENUM(, ESpecifier, No, Yes, NotHandled);

// As RequireEffects of the legacy compiler of a definition (LSA:8710-8795): reports on Node those of RequiredEffects that
// AllowedEffects has not (ReportMissingEffects), in a package uploaded from EnforceEffects. Scope: the scope the definition is in.
void RequireEffects(FGlitchList& Glitches, const FBuiltInTable& Table, const FScope& Scope, const VerseInc::CExpressionBase& Node, const FEffectSet& RequiredEffects,
	const FEffectSet& AllowedEffects, const char* RequiredEffectSourceString, const char* AllowedEffectSourceString,
	VerseLegacy::EDiagnostic Diagnostic = VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed);

// As CAttributable::HasAttributeClass: whether one of Attributes is the built-in class Class, however it is named
ESpecifier HasAttributeClass(TConstArrayView<FDefinitionAttribute> Attributes, const TQueryHandle<FBuiltInDefinition>& Class);

// As CAttributable::HasAttributeClassHack once the attributes are analyzed: whether one of Attributes is Class by its name,
// plain or qualified. A type alias of the class is not.
ESpecifier HasAttributeClassHack(TConstArrayView<FDefinitionAttribute> Attributes, const TQueryHandle<FBuiltInDefinition>& Class);

// As CAttributable::HasAttributeClass of the attributes of Class, a class an attribute is: of a built-in class as the table has
// them, of a definition of a scoped level those of every access level (AddStandardAccessLevelAttributes), of any other class
// of the source those of its name and of its definition.
// A query that calls it registers with AddAccessLevelAnalysis and AddTypeDeclarationWords.
ESpecifier HasClassAttribute(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FBuiltInTable& Table, const TQueryHandle<FDefinition>& Class,
	const TQueryHandle<FBuiltInDefinition>& AttributeClass);

// As CDefinition::IsFinal and IsNative of a definition of the source, and CFunction::IsConstructor: of the attributes of its
// name and of its definition
ESpecifier IsFinal(const FBuiltInTable& Table, const FDefinitionAttributes& Attributes);
ESpecifier IsNative(const FBuiltInTable& Table, const FDefinitionAttributes& Attributes);
ESpecifier IsConstructor(const FBuiltInTable& Table, const FDefinitionAttributes& Attributes);

// As CClass::IsNative of the definition of a class, struct or interface: the class of a parametric type has the `native`
// its function gave it (MovedAttributes)
ESpecifier IsNativeClass(const FBuiltInTable& Table, const FDefinitionAttributes& Attributes);

// The attributes of the macro of Class: as CClass::GetEffectAttributable, of an instance of a parametric class its class's
TConstArrayView<FDefinitionAttribute> GetEffectAttributes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class);

// As CClass::IsUnique, of the classes InheritanceClosureQuery has
ESpecifier IsUnique(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FBuiltInTable& Table, const TQueryHandle<FDefinition>& Class);

// As SemanticTypeUtils::IsAttributeType, of Class, a class, struct or interface of the source or the function of a parametric
// type: by its super class chain
ESpecifier IsAttributeType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class);

// As ValidateNonAttributeType (LSA:24382-24403): reports on Node a Type that is a class `attribute` or below it. False if
// not handled.
bool ValidateNonAttributeType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FType>& Type, const VerseInc::CExpressionBase& Node,
	FGlitchList& Glitches);

struct FClassSpecifiers
{
	static constexpr bool bUsesPackedSerializer = true;

	// False of a definition the legacy compiler makes no class, struct or interface of, which has nothing else
	bool bClass = false;

	// As CClass::_ConstructorEffects
	FEffectSet ConstructorEffects;

	// As CClass::DerivedConstructorAccessLevel, stated where _ConstructorAccessLevel is set
	FDefinitionAccessLevel ConstructorAccess;

	// As CClass::IsAbstract, IsUnique, HasAttributeClass of `final` on its effect attributes, IsPersistable and IsCastable
	ESpecifier Abstract = ESpecifier::No;
	ESpecifier Unique = ESpecifier::No;
	ESpecifier Final = ESpecifier::No;
	ESpecifier Persistable = ESpecifier::No;
	ESpecifier Castable = ESpecifier::No;
};
NESS_REFLECT_STRUCT(, FClassSpecifiers, void, bClass, ConstructorEffects, ConstructorAccess, Abstract, Unique, Final, Persistable, Castable);

// What the specifiers of `class<..>`, `struct<..>` or `interface<..>` say of Class, the definition of one of Project, or the
// function's of a parametric type, with what it inherits of them. It reads the super types and the attributes of each class
// it inherits from, and no member: whether the class is concrete is ClassConcreteQuery's (ConcreteQueries.h).
// Its glitch list has the errors of the effects as written: as GetAndValidateClassEffectsFromAttributes of the legacy compiler.
void ClassSpecifiersQuery(IQueryContext& Context, TOutputHandle<FClassSpecifiers> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class);

// As CEnumeration::EEnumOpenness
enum class EEnumOpenness : uint8
{
	Closed,
	Open,

	// Both `open` and `closed`
	Invalid,

	// An attribute that may say `open` or `closed` is not handled
	NotHandled,
};
NESS_REFLECT_ENUM(, EEnumOpenness, Closed, Open, Invalid, NotHandled);

struct FEnumSpecifiers
{
	static constexpr bool bUsesPackedSerializer = true;

	// False of a definition the legacy compiler makes no enumeration of, which has nothing else
	bool bEnumeration = false;

	// As CEnumeration::GetOpenness and IsPersistable
	EEnumOpenness Openness = EEnumOpenness::Closed;
	ESpecifier Persistable = ESpecifier::No;
};
NESS_REFLECT_STRUCT(, FEnumSpecifiers, void, bEnumeration, Openness, Persistable);

// What the specifiers of `enum<..>` say of Enumeration, the definition of one of Project
void EnumSpecifiersQuery(IQueryContext& Context, TOutputHandle<FEnumSpecifiers> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Enumeration);
