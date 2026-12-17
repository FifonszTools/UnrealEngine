// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

class FQueryRegistration;

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The checks of Class as one that is `persistable`, Class the definition of a class, struct or interface of Project, or the
// function's of a parametric type. Adds what it reports to Glitches, and nothing a class is reads it:
// SnippetGlitchesQuery alone asks. A class or a struct that is not persistable, and an interface, has none.
// As what AnalyzeClass of the legacy compiler does of a persistable class and struct:
// - a class: a super class is persistable (3665) and of the package of the class (3708), and then no data member that
//   overrides none has a name that a data member of a class up the super class chain has (3707,
//   ValidatePersistableClassFieldNames); from the upload version of PersistableClassesMustNotImplementInterfaces, no
//   interface (3665); not `unique` (3664), as ValidatePersistableClass
// - a class and a struct: not the class of a parametric type (3502), and each data member's type can be required to be
//   `persistable` (3662, ValidatePersistableDataMemberType)
// Whether the class is persistable is ClassSpecifiersQuery's, and that a class below a persistable class is persistable
// (3709) is CheckClassSuperTypes's. It reads the super types, whether the super class is persistable, the
// attributes of the class's macro, the members of the class (TypeMembersQuery) and the type of each data member
// (DataDefinitionTypeQuery), which it relates to the persistable type (Constrain); and of a class with a persistable
// super class, for each of its data members those of that name of each class up the chain (TypeMemberQuery) and, where
// one has it, what the data member overrides (OverrideLinksQuery).
// Each of these is a part, and each data member is one. A part that reads something that is not handled reports nothing and
// it is false; the glitches are those of the other parts. Not handled: whether the class or its super
// class is persistable; a super type list that is not handled, and a class whose closure is not known
// (InheritanceClosureQuery), as one that inherits from itself or from such a class; an attribute of the macro that may be
// `unique`; a parametric type whose signature is not handled, for its name; a member TypeMembersQuery does not handle; a
// data member whose type, or whose relation to the persistable type, is not handled; a data member whose default value
// holds a definition, in a package uploaded before such a definition is the value's own
// (ScopeDefinitionsToDefaultInitializers), and such a data member of a class up the chain; a built-in class up the chain;
// and an override link that is not handled, of a data member whose name a class up the chain has.
bool CheckClassPersistable(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, FGlitchList& Glitches);

// The version of CheckClassPersistable, and what it reads alone. A query that calls it registers with it and
// AddExpressionAnalysis.
void AddClassPersistableCheck(FQueryRegistration& Registration);
