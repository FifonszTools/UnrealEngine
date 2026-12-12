// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/IdentifierLine.h"
#include "Compiler/LookupQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"

#include "uLang/Common/Text/UTF8String.h"

// The names of the built-in macros of the legacy compiler: no definition is looked up for the name of a call of one
struct FMacroWords
{
	// Of every package
	TArray<uLang::CUTF8String> Words;

	// Of a package uploaded at a version that has the macro: EnableAwaitMacro, EnableBatchMacro, EnableFirstMacro, EnableProfileMacro
	TArray<uLang::CUTF8String> AwaitWords;
	uLang::CUTF8String BatchWord;
	uLang::CUTF8String FirstWord;
	uLang::CUTF8String ProfileWord;

	// Where unions are enabled
	uLang::CUTF8String UnionWord;
};
NESS_REFLECT_STRUCT(, FMacroWords, void, Words, AwaitWords, BatchWord, FirstWord, ProfileWord, UnionWord);

// From the reserved symbols of the legacy compiler
FMacroWords MakeMacroWords();

// As AnalyzeIdentifier takes Name, the name of a macro call with no context, as a built-in macro in a package of the version
bool IsMacroWord(const FMacroWords& Words, const uLang::CUTF8StringView& Name, uint32 UploadedAtFNVersion, bool bEnableUnions);

struct FIdentifierDump
{
	// By place
	TArray<FIdentifierLine> Lines;
};
NESS_REFLECT_STRUCT(, FIdentifierDump, void, Lines);

// The identifier dump (DUMP-SPEC.md) of Member, a top-level member of a snippet of Project or a member of the body of a
// `module{..}` definition that gives its module a part: the members of such a body are not in the dump of the definition.
// The Legacy side is ListLegacyIdentifiers.
void IdentifierDumpQuery(IQueryContext& Context, TOutputHandle<FIdentifierDump> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Member);

// The reason of a line whose name is not looked up from its scope. None of Scope.
EIdentifierNotHandled GetNotHandled(EIdentifierLookupKind Kind);

// "qualifier", "attribute of class". Empty of a line with a resolution.
uLang::CUTF8String GetNotHandledReason(const FIdentifierLine& Line);

// What a line of the query side prints after "->": "<d>", "error (<d>)", "not handled: <reason>"
uLang::CUTF8String GetResolutionText(const FIdentifierLine& Line);

// Whether Line, of the query side, says what the Legacy compiler says of the identifier (DUMP-SPEC.md, section 1): the same
// resolution, or "error (<d>)" where Legacy has "error", or has "<d>" in a build that reported an error
bool IsSameResolution(const FIdentifierLine& Line, const uLang::CUTF8String& LegacyResolution, bool bLegacyHasErrors);
