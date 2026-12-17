// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

class FQueryRegistration;

// The checks of Definition, a data definition of Project that is a member of a module or of a class, struct or interface,
// that read what its type and its value do not: the relations of its type, the effects and the access level of its class's
// constructor, and the member it overrides. Adds what it reports to Glitches, and no type or lookup reads it.
// Each is a check of AnalyzeDataDefinition of the legacy compiler; those of an attribute by where it is written are
// DefinitionAttributeGlitchesQuery's:
// - a `var` of a module whose type is no weak map (3502)
// - a `var` of a class, and `live` with a value domain: `allocates` is required of the context, the effects of the class's
//   constructor (3512)
// - a member with no value that fewer can access than can construct its class (3593), of an interface from the upload
//   version that enforces it
// - a member that has `predicts`, its own or that of the member it overrides, of a type that cannot be one (3502), and
//   one of the class of a parametric type in a package that cannot access `epic_internal` (3502)
// - a member of a native class, struct or interface whose type has a struct that is not native (3563)
// An extension field has nothing reported: it is no data member. Not asked of a definition in a body.
// - a persistent `var` of a module beyond the limits of its package (3502): PersistentVarsQuery
// A check that reads something that is not handled reports nothing and it is false; the glitches are those
// of the other checks. Not handled: a `var` of a module whose relation to a weak map is not handled, and a persistent one
// where a `var` of a module of a package of the source is not handled;
// the effects of a class's constructor that are not known; an attribute that may be `predicts`, and a call as a specifier
// of the name, which may be an accessor; a constructor whose level is not public, and an accessibility scope, its relation
// or its text that is not handled; a `predicts` member whose type is a struct or has one in it, or is not handled.
bool CheckDataMember(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FGlitchList& Glitches);

// The version of CheckDataMember, and what it reads alone. A query that calls it registers with it and
// AddExpressionAnalysis.
void AddDataMemberCheck(FQueryRegistration& Registration);

// As CAstPackage::_NumPersistentVars and _NumNonClassPersistentVars of the legacy compiler
struct FPackagePersistentVars
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDesugaredPackage> Package;
	int32 NumPersistentVars = 0;

	// Those whose value is no class
	int32 NumNonClassPersistentVars = 0;
};
NESS_REFLECT_STRUCT(, FPackagePersistentVars, void, Package, NumPersistentVars, NumNonClassPersistentVars);

struct FPersistentVars
{
	static constexpr bool bUsesPackedSerializer = true;

	// Each package whose role is source that has a persistent `var`
	TOffsetArray<FPackagePersistentVars> Packages;

	// As _HasPersistentClass: the value of one of them is a class
	bool bHasPersistentClass = false;

	// A `var` of a module of such a package has a type or a key that is not handled: the counts are no answer
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FPersistentVars, void, Packages, bHasPersistentClass, bNotHandled);

// The persistent `var`s of the modules of the program of Project: a `var` of a module whose type is a weak map with a key
// that is a persistent class. As ValidateModuleScopedVarDef of the legacy compiler counts them (LSA:21444-21463).
void PersistentVarsQuery(IQueryContext& Context, TOutputHandle<FPersistentVars> OutHandle, TQueryHandle<FDesugaredProject> Project);
