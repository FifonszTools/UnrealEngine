// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LookupQueries.h"
#include "QueryEngine/QueryContext.h"

#include "HAL/Platform.h"

class FQueryRegistration;

namespace VerseInc
{
class CExpressionBase;
class CExprIdentifierUnresolved;
}

// The checks of the left side of Definition, a definition of Project that is a member of the source: one of a module, a
// member of a class, struct or interface, an enumerator, or a parameter or type variable of a function. Its glitches are the
// metadata of its output, and no type or lookup reads it.
// So far the name: as RequireNonReservedSymbol of the legacy compiler where AnalyzeFunctionDefinition, AnalyzeDataDefinition,
// AnalyzeTypeDefinition, AnalyzeImport, the definitions of a function's parameters and AnalyzeMacroCall_Enum call it, with
// the Verse version and the upload version of the definition's package. Project is not read.
// Not asked of the function of a `type{..}`, which may be named `_`, nor of a definition in a body.
// Not handled: a `castable_subtype` family call as the value.
void DefinitionNameQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// What DefinitionNameQuery checks. Adds what it reports to Glitches. False where it is not handled: nothing is added.
bool CheckDefinitionName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FGlitchList& Glitches);

// The version of CheckDefinitionName. A query that calls it registers with it, AddReservedSymbols and AddAccessibility.
void AddDefinitionNameCheck(FQueryRegistration& Registration);

// As RequireNonReservedSymbol of the legacy compiler, of Identifier, the name of a definition of a package of the two
// versions: what DefinitionNameQuery reports of a member, for a definition in a body, whose glitches are its root's.
// A query that calls it registers with AddReservedSymbols.
void RequireNonReservedSymbol(IQueryContext& Context, const VerseInc::CExprIdentifierUnresolved& Identifier, uint32 EffectiveVerseVersion, uint32 UploadedAtFNVersion, FGlitchList& Glitches);

// Whether RequireNonReservedSymbol reports nothing of Name. A query that calls it registers with AddReservedSymbols.
bool IsNonReservedSymbol(IQueryContext& Context, const uLang::CUTF8StringView& Name, uint32 EffectiveVerseVersion, uint32 UploadedAtFNVersion);

void AddReservedSymbols(FQueryRegistration& Registration);

// The checks of the qualifier of the name Definition defines, `(Qualifier:)Name`: Definition as of DefinitionNameQuery.
// Adds what it reports to Glitches. False where it is not handled: nothing is added. No type or lookup reads it: the qualifier is kept on the definition; a
// method's override link reads it (OverrideLinksQuery).
// As AnalyzeQualifier and VerifyQualificationIsOk of the legacy compiler (3612) where AnalyzeFunctionDefinition and
// AnalyzeDataDefinition call them, and ProcessQualifier of a class, struct, interface, enumeration, enumerator, module and
// type alias from the upload version that enforces qualified names: the qualifier is a use in the scope the definition is
// written in; of a definition of a module it is to be that module, of a member of a class the class or one it inherits
// from, which has a definition of the name, of an enumerator its enumeration, and `(local:)` is of no member.
// Not what the lookup of the qualifier's name reports (3506, 3588), nor the checks of a use of each of its names, which
// are DefinitionUseValidationQuery's.
// A type alias of the source as the qualifier is the nominal type it names.
// Not handled: a qualifier the lookup does not handle, an alias that is written with a qualifier or a context or names an
// instance of a parametric type, one with attributes, of a parameter and of a `castable_subtype`
// family or `generator` call, the name of a built-in definition in a message and that of the class of a parametric type in
// one of a module or of a class with no definition of the name, and what a class inherits or has of the name where that is
// not known.
bool CheckDefinitionQualifier(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FGlitchList& Glitches);

// The version of CheckDefinitionQualifier. A query that calls it registers with it and AddIdentifierLookup.
void AddDefinitionQualifierCheck(FQueryRegistration& Registration);

// What the legacy compiler makes of the qualifier of the name a definition defines
struct FDefinitionQualifier
{
	// Scope, or else why the qualifier is not handled
	EIdentifierLookupKind Kind = EIdentifierLookupKind::Scope;

	// As CDefinition::_Qualifier: Unknown where none is written, where none is analyzed, and where it is an error
	FQualifier Qualifier;

	// The qualifier, where the legacy compiler analyzes it. Null where it does not, and where none is written.
	const VerseInc::CExpressionBase* Node = nullptr;

	// The scope Node is analyzed from
	TQueryHandle<FScope> Scope;

	// The names of Node were looked up as any use (AnalyzeQualifier): each is a use that is checked
	bool bNamesLookedUp = false;

	// Whether VerifyQualificationIsOk is called of it
	bool bVerified = false;

	// The type alias of the source the qualifier names, of which Kind is Qualifier: what it is takes the type of the alias
	TQueryHandle<FDefinition> Alias;
};

// The qualifier of the name Definition defines, a member of the source, as the legacy compiler analyzes it: a use in the
// scope the definition is written in, of an enumerator in the scope of its enumeration's definition. What
// CheckDefinitionQualifier verifies, what the lookup of the definitions the name conflicts with is made with
// (DefinitionConflictsQuery), and what DefinitionUseValidationQuery checks the names of. With Glitches, what the analysis reports. A query that calls it registers with
// AddIdentifierLookup. It has no version of its own: the version of every query that calls it changes with it.
FDefinitionQualifier AnalyzeDefinitionQualifier(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition, FGlitchList* Glitches = nullptr);

// The same, and of a qualifier that names a type alias of the source the nominal type the alias is (AnalyzeQualifier,
// LSA:20961-20971). It asks for the type of the alias: for a query that reads types, as the checks of a definition and
// an override link, and none that a lookup made for a type expression reads.
FDefinitionQualifier AnalyzeDefinitionQualifierOfTypes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition,
	FGlitchList* Glitches = nullptr);
