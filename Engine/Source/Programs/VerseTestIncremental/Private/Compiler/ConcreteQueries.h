// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

// Whether a class is concrete: as CClass::IsConcrete and IsMarkedConcrete of the legacy compiler at the end of a compile.
// Of the specifiers of a class this alone reads the members of the class and which of them a member with a value overrides,
// so it is no part of ClassSpecifiersQuery. What a data member overrides is read of the override candidates
// (OverrideCandidatesQuery), which read no type. No relation between types reads it (TypeRelations.h): a class named as a
// value does, for the constraints of its type.

struct FClassConcrete
{
	// Not handled where a data member has no value, one of its name has one, and the candidate of that one is not handled
	ESpecifier Concrete = ESpecifier::No;
	ESpecifier MarkedConcrete = ESpecifier::No;
};
NESS_REFLECT_STRUCT(, FClassConcrete, void, Concrete, MarkedConcrete);

// Of Class, the definition of a class, struct or interface of Project, or the function's of a parametric type. It reads the
// super types and the attributes of each class it inherits from, the members of each, and what those with a value override.
// No of both for a definition the legacy compiler makes no class of.
void ClassConcreteQuery(IQueryContext& Context, TOutputHandle<FClassConcrete> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class);
