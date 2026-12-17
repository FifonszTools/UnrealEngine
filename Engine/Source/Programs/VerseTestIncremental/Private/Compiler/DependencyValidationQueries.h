// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

class FQueryRegistration;

// Whether Definition, a definition of Project that is a member of the source, depends on a definition that is less accessible
// or available from a later version than it is: as DetectInaccessibleTypeDependencies of the legacy compiler, with its
// DetectInaccessibleDependency, DetectAvailableMismatch and DetectAvailableMismatchInAttributes. Adds what it reports to
// Glitches. False where it is not handled: nothing is added. No type or lookup reads it.
// The dependencies are the classes, structs, interfaces, enumerations and modules in the type of a data definition, in the
// signature of a function and in what a type alias names: each once, an instance of a parametric type with its arguments, a
// type variable of an explicit type parameter with its bound. A class of a parametric type is as accessible as its function.
// The function, or the data that is one, that is the value domain of a data definition is a dependency whatever the level of
// the definition is, and so is the union of a variant that is one.
// A public or protected definition that is accessible from outside its module is checked against where each dependency is
// accessible from (GetAccessibilityScope), and one in a package with a Verse scope of PublicAPI that is accessible universally
// against the Verse scope of the dependency's package. In a package with a Verse scope of PublicAPI or InternalAPI every
// definition is checked against the version its dependencies are available from, as are the classes of its attributes and
// those of a class or an interface, and the modules a `scoped{..}` among them names.
// The super types of a class are no dependencies. Nothing is asked of a definition in a body, of a parameter or of an
// enumerator.
// Not handled, and then nothing is reported: a definition whose type, signature, level or attributes are not handled; a type
// with a `union` or a module in it; a value domain that is a function named with a qualifier, or a variant whose union is
// not named by its own name alone; a level, a chain of overrides or a relation of two classes that an accessibility scope
// reads and that is not handled; a member whose first definition by its override links is not the one by its candidates
// (IsAccessibilityRootLinked), as one that overrides by its candidate and has no link and a method that is linked with no
// `override`; a `scoped{..}`
// attribute that names modules by anything but their names or paths; and, where versions are compared, a definition, a
// dependency or a definition around one of them with an attribute that is not handled, or with `@available` where the name
// does not mean the built-in class alone: the version is read by the attribute's name (GetCombinedAvailableVersion).
bool CheckDefinitionDependencies(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FGlitchList& Glitches);

// The version of CheckDefinitionDependencies. A query that calls it registers with it, AddIdentifierLookup,
// AddTypeRelations, AddAvailableWords and AddAccessLevelAnalysis.
void AddDefinitionDependenciesCheck(FQueryRegistration& Registration);
