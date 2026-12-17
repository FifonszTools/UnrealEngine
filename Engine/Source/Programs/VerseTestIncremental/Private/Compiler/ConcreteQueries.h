// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

struct FClassType;

// Whether a class is concrete: as CClass::IsConcrete and IsMarkedConcrete of the legacy compiler at the end of a compile.
// Of the specifiers of a class this alone reads the members of the class and which of them a member with a value overrides,
// so it is no part of ClassSpecifiersQuery. What a data member overrides is read of the override candidates
// (OverrideCandidatesQuery), which read no type. What reads it for the constraints a class satisfies: a class named as a
// value, a class that flows into a flow type of an analysis, and the code of the type of a class alone.

struct FClassConcrete
{
	static constexpr bool bUsesPackedSerializer = true;

	// Not handled where a data member has no value, one of its name has one, and the candidate of that one is not handled
	ESpecifier Concrete = ESpecifier::No;
	ESpecifier MarkedConcrete = ESpecifier::No;
};
NESS_REFLECT_STRUCT(, FClassConcrete, void, Concrete, MarkedConcrete);

// Of Class, the definition of a class, struct or interface of Project, or the function's of a parametric type. It reads the
// super types and the attributes of each class it inherits from, the members of each, and what those with a value override.
// No of both for a definition the legacy compiler makes no class of.
void ClassConcreteQuery(IQueryContext& Context, TOutputHandle<FClassConcrete> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class);

// As SemanticTypeUtils::PositiveTypeConstraints of a class: castable as ClassSpecifiersQuery has it, concrete as
// ClassConcreteQuery. Of an instance of a parametric class those of its class. False if not handled.
[[nodiscard]] bool GetClassTypeConstraints(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FClassType& Class, Verse::ETypeConstraintFlags& OutConstraints);

// As SemanticTypeUtils::TypeLiteralConstraints of Class with ReferencingScope, a scope of a package of UploadedAtFNVersion:
// what a use of the class as a value in that scope satisfies. False if not handled. A query that calls it registers with
// AddAccessLevelAnalysis.
[[nodiscard]] bool GetTypeLiteralConstraints(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& ReferencingScope, uint32 UploadedAtFNVersion,
	const TQueryHandle<FDefinition>& Class, Verse::ETypeConstraintFlags& OutConstraints);
