// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/GlitchRecord.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FCompatConstraintValidation
{
	static constexpr bool bUsesPackedSerializer = true;

	// Something the check reads is not handled: the check, or the part of it that reads it, is not made and reports nothing
	bool bNotHandled = false;

	// Of a module that no `module{..}` definition gives a part: the package its glitches are reported of. Null of any other.
	TQueryHandle<FDesugaredPackage> Package;

	// The glitches of that package, each with no place
	TOffsetArray<FGlitchRecord> PackageGlitches;
};
NESS_REFLECT_STRUCT(, FCompatConstraintValidation, void, bNotHandled, Package, PackageGlitches);

// What the legacy compiler reports of Definition, a definition of the program, for the definitions under the compat
// constraint roots that constrain it (ConstrainingDefinitionsQuery). Its glitches are the metadata of its output, and those
// of a module with no `module{..}` definition are in the output, for its package.
// As LinkDefinitionCompatConstraint reports of the definitions of each scope that constrains Definition and has its
// definitions linked (LSA:3949-4022): one that the scope of Definition has no definition for (3643, the warning 2005 for a
// package of the soft persistence role), and one it has several for (3644), each on the definition of the scope
// (GetErrorAstNodeForScope).
// A package of the persistence role reports a missing definition, and one of either persistence role several, only of a
// definition with the mark of persistence: a persistable class, struct, enumeration or union, what is in one, a `var` of a
// module that is a persistent weak map, and the modules around these. Not handled: the mark of an entitlement, and what a
// package of the persistence role reports of a missing entitlement (2305).
// As AnalyzeDefinitionCompatConstraints of Definition and each definition that constrains it (LSA:3293-3384), where the
// legacy compiler comes to the two from the root module of the role (LSA:3387-3466): the constraint has the mark of
// persistence, or is of the general role and visible in a digest, and so has each definition it is in, whose kind is that
// of what it constrains. Two definitions of another kind, and a class with an interface, report 3645 (2007 for a package of
// the soft persistence role); so do the types of two data definitions and of two functions that are not compatible, the
// first equivalent to the second remapped (RemapTypeFromCompatConstraintRoot) for an instance member that is not a `final`
// function and a subtype of it for any other (LSA:2536-2657). 3645 too: a function for a constructor, a super class or a
// super interface that the class is no subtype of, a closed enumeration or union that is opened, an enumerator or a variant
// added to one that is not open, and a variant with another payload.
// Of the general role: a definition less accessible than it was, with the scopes of the constraint remapped, and of a class
// its constructor (3646), and an instance member made `final` (3649). A field added to a struct (3647, 2019 for the soft
// persistence role); 3648 (2008): a data member added with no default value, a function added with no implementation, a
// struct for a class that is not `final` or has a super type, and a class for a struct; 3648: `final` or `abstract` added
// to a class, `unique` or `final_super` removed, a super type of a `final_super` class that is no longer its own, a default
// value of an instance member removed, enumerators or variants in another order, and a module alias or a type alias of
// another value; a web data sync attribute removed (3694).
// TODO: the checks that report 2021 and 2305, each where the legacy compiler has it in the check
void CompatConstraintValidationQuery(IQueryContext& Context, TOutputHandle<FCompatConstraintValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

struct FConstrainedModules
{
	static constexpr bool bUsesPackedSerializer = true;

	// Each once, in the order of the roots and of one root from its root module down
	TOffsetArray<TQueryHandle<FDefinition>> Modules;
};
NESS_REFLECT_STRUCT(, FConstrainedModules, void, Modules);

// The modules of the program that a module under a compat constraint root constrains with its definitions linked: those
// CompatConstraintValidationQuery may report of with no `module{..}` definition to list it by. It walks the modules under
// the compat constraint roots alone.
void ConstrainedModulesQuery(IQueryContext& Context, TOutputHandle<FConstrainedModules> OutHandle, TQueryHandle<FDesugaredProject> Project);
