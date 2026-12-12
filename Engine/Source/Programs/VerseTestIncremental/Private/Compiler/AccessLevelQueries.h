// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

class FQueryRegistration;

enum class EDefinitionAccessLevelKind : uint8
{
	// A form that is not analyzed yet, or one that is an error. Nothing is reported for either.
	NotHandled,

	HasLevel,
};
NESS_REFLECT_ENUM(, EDefinitionAccessLevelKind, NotHandled, HasLevel);

// Who can access a definition
struct FDefinitionAccessLevel
{
	EDefinitionAccessLevelKind Kind = EDefinitionAccessLevelKind::NotHandled;

	// As CDefinition::DerivedAccessLevel of the legacy compiler
	EAccessLevel Level = EAccessLevel::Internal;

	// An attribute of the definition says the level. If not, it is the default of the scope the definition is in.
	bool bStated = false;

	/** Modules a scoped level allows, as written */
	TArray<TQueryHandle<FModuleParts>> Scopes;
};
NESS_REFLECT_STRUCT(, FDefinitionAccessLevel, void, Kind, Level, bStated, Scopes);

// The access level of Definition, a definition a lookup in Project gives: a member of a snippet or of the body of a `module{..}`,
// a member of a class, struct or interface, an enumerator, a parameter or type variable of a function, a built-in definition,
// or a module.
// An attribute that says a level is a built-in access level, `scoped{..}` with module paths or submodule names, or a definition
// of a scoped level. Not handled where an attribute is none of these and may say one, and of a member of a class whose name a
// super type has too: its level is that of the member it overrides.
void DefinitionAccessLevelQuery(IQueryContext& Context, TOutputHandle<FDefinitionAccessLevel> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

struct FScopedAccessLevelDefinition
{
	/** Modules it allows, as written */
	TArray<TQueryHandle<FModuleParts>> Scopes;
};
NESS_REFLECT_STRUCT(, FScopedAccessLevelDefinition, void, Scopes);

// The modules of Definition, a definition of Project whose value is `scoped{..}`, as `z_scope := scoped{..}`.
// No modules if not handled, as a handled `scoped{..}` has at least one, or for any other definition.
void ScopedAccessLevelDefinitionQuery(IQueryContext& Context, TOutputHandle<FScopedAccessLevelDefinition> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

namespace VerseInc
{
struct SAttribute;
}

// The attributes of a definition that DefinitionAccessLevelQuery reads
struct FAccessAttributes
{
	// The name's, then the definition's: those SeparateAccessAttributes takes
	TArray<const VerseInc::SAttribute*> Attributes;

	// Data: its other attributes, those not known to be access attributes among them. Their names are looked up from the
	// same scope the same way.
	TArray<const VerseInc::SAttribute*> OtherAttributes;

	// Where their names are looked up from, as AnalyzeAttributes: of a member of a class the scope the class is in
	TQueryHandle<FScope> Scope;

	// How their names are looked up: as any use for data, and with no access filter for any other kind
	FLookupNameFunction LookupNameFunction = nullptr;

	// Whether an attribute is one of them is not handled: there may be more
	bool bNotHandled = false;
};

// The access attributes of Definition, a member of the source. None of a parameter or type variable, whose attributes are
// never analyzed, of an enumerator, whose level no attribute sets, and of a `module{..}` definition that is not the first
// explicit one of its module. With bNoLookup an attribute that is one only by a lookup is not handled.
// A query that calls it registers with AddAccessLevelAnalysis and AddIdentifierLookup.
FAccessAttributes GetAccessAttributes(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition, bool bNoLookup = false);
void AddAccessLevelAnalysis(FQueryRegistration& Registration);

// Whether DefinitionAccessLevelQuery looks no name up for Definition and for each definition it is in: each has the default of
// its scope, or what specifiers that are names of built-in access classes say. False where a level takes a lookup, as
// `scoped{..}` and a level of the source do, or is not handled. IsAccessibleFrom of such a definition reads no `using`.
// A query that calls it registers with AddAccessLevelAnalysis and AddIdentifierLookup.
bool HasAccessLevelWithNoLookup(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition);

// Whether a definition can be used from a scope
enum class EAccessible : uint8
{
	No,
	Yes,

	// The level is not handled, or is one a `scoped{..}` may grant outside the definition's module
	NotHandled,
};

// Whether Definition, a definition of Project, is accessible from Scope: by its access level, and by that of each definition it
// is in. As CDefinition::IsAccessibleFrom and CScope::CanAccess of the legacy compiler.
// A query that calls it registers with AddAccessibility.
EAccessible IsAccessibleFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const TQueryHandle<FScope>& Scope);
void AddAccessibility(FQueryRegistration& Registration);
