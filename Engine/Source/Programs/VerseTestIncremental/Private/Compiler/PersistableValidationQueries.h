// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The checks of Class as one that is `persistable`, Class the definition of a class, struct or interface of Project, or the
// function's of a parametric type. Its glitches are the metadata of its output, and nothing a class is reads it:
// SnippetGlitchesQuery alone asks. A class or a struct that is not persistable, and an interface, has none.
// As what AnalyzeClass of the legacy compiler does of a persistable class and struct (LSA:6613-6620, 6824-6854):
// - a class: no super class and, from the upload version of PersistableClassesMustNotImplementInterfaces, no interface
//   (3665), `final` (3663), not `unique` (3664), as ValidatePersistableClass
// - a class and a struct: not the class of a parametric type (3502), and each data member's type can be required to be
//   `persistable` (3662, ValidatePersistableDataMemberType)
// Whether the class is persistable is ClassSpecifiersQuery's. It reads the super types, the attributes of the class's macro,
// the members of the class (TypeMembersQuery) and the type of each data member (DataDefinitionTypeQuery), which it relates
// to the persistable type (Constrain).
// Each of these is a part, and each data member is one. A part that reads something that is not handled reports nothing and
// the output says not handled; the glitches are those of the other parts. Not handled: whether the class is persistable; a
// super type list that is not handled, and a class whose closure is not known (InheritanceClosureQuery), as one that
// inherits from itself or from such a class; an attribute of the macro that may be `final` or `unique`; a
// parametric type whose signature is not handled, for its name; a member TypeMembersQuery does not handle; a data member
// whose type, or whose relation to the persistable type, is not handled; and a data member whose default value holds a
// definition, in a package uploaded before such a definition is the value's own (ScopeDefinitionsToDefaultInitializers).
void PersistableValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class);
