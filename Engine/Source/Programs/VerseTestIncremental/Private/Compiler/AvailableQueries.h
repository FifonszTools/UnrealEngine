// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class FQueryRegistration;

namespace VerseInc
{
class CExprDefinition;
class CExpressionBase;
} // namespace VerseInc

// The upload version from which a definition is found by a lookup made for another package
struct FAvailableVersion
{
	static constexpr bool bUsesPackedSerializer = true;

	// False where no `@available` says one: the definition is found from every version
	bool bHasVersion = false;

	// As MinUploadedAtFNVersion of `@available`
	uint64 Version = 0;
};
NESS_REFLECT_STRUCT(, FAvailableVersion, void, bHasVersion, Version);

// What the `@available` of Definition itself says, read as DefinitionAvailableVersionQuery reads it. As
// GetAvailableAttributeVersion of a definition of the legacy compiler (LegacyAvailableAttributeUtils.cpp:130-151).
// A query that calls it registers with AddAvailableWords.
FAvailableVersion GetOwnAvailableVersion(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition);

// The version a lookup compares for Definition, a definition of Project: what its own `@available` says, with what those of
// the definitions it is in say. Read from the syntax of the attribute: an argument that is no literal gives no version.
// As CalculateLookupAvailableAttributeVersion of the legacy compiler.
void DefinitionAvailableVersionQuery(IQueryContext& Context, TOutputHandle<FAvailableVersion> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// Whether a lookup made for Package finds Definition, a definition of Project: Package is an API package, the definition is
// its own, or its upload version is not below the definition's. As IsDefinitionVisibleFromPackage of the legacy compiler.
bool IsDefinitionVisibleFromPackage(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const TQueryHandle<FDesugaredPackage>& Package);

// What the first `@available` attribute that says a version says, among those of SuperType, an expression of the super types
// of a class: the upload version from which a user package has that super type. As the super types task of AnalyzeClass of
// the legacy compiler reads it (LSA:6226-6240). A query that calls it registers with AddAvailableWords.
FAvailableVersion GetSuperTypeAvailableVersion(IQueryContext& Context, const VerseInc::CExpressionBase& SuperType);

// The upload version a lookup made for Package compares that of a super type with: its own, and that of every version for an
// API package and for no package. As ContextVersion of CClass::FindInstanceMember of the legacy compiler.
uint64 GetSuperTypeContextVersion(const TQueryHandle<FDesugaredPackage>& Package);

// What the `@available` of Definition, a `module{..}` definition, says: with bWithName the attributes of its name before
// those of the definition. A query that calls it registers with AddAvailableWords.
FAvailableVersion GetModuleDefinitionAvailableVersion(IQueryContext& Context, const VerseInc::CExprDefinition& Definition, bool bWithName);

// Adds the data GetSuperTypeAvailableVersion and GetModuleDefinitionAvailableVersion read
void AddAvailableWords(FQueryRegistration& Registration);

// The version the `@available` of Definition, a definition of Project, and of each definition it is in say together: the
// greatest of them, and zero where none says one. As CalculateCombinedAvailableAttributeVersion of the legacy compiler.
// Read from the syntax of the attribute, by its name, as DefinitionAvailableVersionQuery reads it.
// A query that calls it registers with AddAvailableWords.
uint64 GetCombinedAvailableVersion(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition);

// Whether the version DefinitionAvailableVersionQuery and GetCombinedAvailableVersion read of Start, a definition of Project,
// by the name `available` is the one the legacy compiler has: every `@available` of Start and of the definitions it is in
// means the built-in class where it is written, and none of their attributes is not handled, as one written with a
// qualifier or through an alias is. A query that calls it registers with AddAccessLevelAnalysis and AddIdentifierLookup.
bool IsAvailableVersionByName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Start);

// As Definition._EnclosingScope.GetPackage() of the legacy compiler, of Definition, a definition of Project: the package of
// the scope it is written in, of a module that of the first part of the module it is in. Null of a built-in definition, whose
// package is no package of the project, and of a module of the program.
TQueryHandle<FDesugaredPackage> GetEnclosingScopePackage(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition);
