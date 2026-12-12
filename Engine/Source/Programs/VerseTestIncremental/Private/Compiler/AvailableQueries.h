// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "HAL/Platform.h"

class FQueryRegistration;

namespace VerseInc
{
class CExpressionBase;
}

// The upload version from which a definition is found by a lookup made for another package
struct FAvailableVersion
{
	// False where no `@available` says one: the definition is found from every version
	bool bHasVersion = false;

	// As MinUploadedAtFNVersion of `@available`
	uint64 Version = 0;
};
NESS_REFLECT_STRUCT(, FAvailableVersion, void, bHasVersion, Version);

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

// Adds the data GetSuperTypeAvailableVersion reads
void AddAvailableWords(FQueryRegistration& Registration);
