// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/IdentifierLine.h"
#include "Compiler/LookupQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"

#include "uLang/Common/Text/UTF8String.h"

namespace VerseLegacy::Verse::Vst
{
struct Node;
} // namespace VerseLegacy::Verse::Vst

// The names of the built-in macros of the legacy compiler: no definition is looked up for the name of a call of one
struct FMacroWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// Of every package
	TOffsetArray<FOffsetString> Words;

	// Of a package uploaded at a version that has the macro: EnableAwaitMacro, EnableBatchMacro, EnableFirstMacro, EnableProfileMacro
	TOffsetArray<FOffsetString> AwaitWords;
	FOffsetString BatchWord;
	FOffsetString FirstWord;
	FOffsetString ProfileWord;

	// Where unions are enabled
	FOffsetString UnionWord;
};
NESS_REFLECT_STRUCT(, FMacroWords, void, Words, AwaitWords, BatchWord, FirstWord, ProfileWord, UnionWord);

// From the reserved symbols of the legacy compiler
FMacroWords MakeMacroWords();

// As AnalyzeIdentifier takes Name, the name of a macro call with no context, as a built-in macro in a package of the version
bool IsMacroWord(const FMacroWords& Words, const uLang::CUTF8StringView& Name, uint32 UploadedAtFNVersion, bool bEnableUnions);

struct FIdentifierDump
{
	static constexpr bool bUsesPackedSerializer = true;

	// By place
	TOffsetArray<FIdentifierLine> Lines;
};
NESS_REFLECT_STRUCT(, FIdentifierDump, void, Lines);

// The identifier dump of Member, a top-level member of a snippet of Project or a member of the body of a
// `module{..}` definition that gives its module a part: the members of such a body are not in the dump of the definition.
// The Legacy side is ListLegacyIdentifiers.
void IdentifierDumpQuery(IQueryContext& Context, TOutputHandle<FIdentifierDump> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Member);

// The line of a place of an expression: at where VstNode starts, with its element and where it ends as the text
FIdentifierLine MakeExpressionLine(const VerseLegacy::Verse::Vst::Node& VstNode);

// The attribute VstNode is, or is under: the node the parser put in an attribute holder. Null if it is under none.
const VerseLegacy::Verse::Vst::Node* GetAttributeVst(const VerseLegacy::Verse::Vst::Node* VstNode);

// Whether AttributeVst, an attribute as the parser made it, has arguments: a macro call, `@c{..}`, or a call, `@f(..)`.
// Not a name, a dotted name, a literal or a type former.
bool IsAttributeWithArguments(const VerseLegacy::Verse::Vst::Node& AttributeVst);

// A definition as a line says it: "class (/p:)c@File.verse:3:1". Opens the Vst of the name of a member of the source.
// MemberKind: of a parameter or type variable of a function, the kind GetFunctionMemberState says. Else null.
// bOutHasKind: false where GetDefinitionKind does not say the kind, as of a `union`: the text then starts with `definition`.
// bWithPlace: false of a definition the legacy analyzer makes with no node of its own, which has no place.
// A query that calls it registers with AddAccessLevelAnalysis and AddTypeDeclarationWords.
uLang::CUTF8String GetDefinitionText(IQueryContext& Context, const FDefinition& Definition, const EDefinitionKind* MemberKind, bool bWithPlace, bool& bOutHasKind);

// The reason of a line whose name is not looked up from its scope. None of Scope.
EIdentifierNotHandled GetNotHandled(EIdentifierLookupKind Kind);

// "qualifier", "attribute of class". Empty of a line with a resolution.
uLang::CUTF8String GetNotHandledReason(const FIdentifierLine& Line);

// What a line of the query side prints after "->": "<d>", "error (<d>)", "not handled: <reason>"
uLang::CUTF8String GetResolutionText(const FIdentifierLine& Line);

// Whether Line, of the query side, says what the Legacy compiler says of the identifier: the same
// resolution, or "error (<d>)" where Legacy has "error"
bool IsSameResolution(const FIdentifierLine& Line, const uLang::CUTF8String& LegacyResolution);

// Whether Line, of the query side, is "error (<d>)" where Legacy has "<d>"
bool IsRejectedDefinition(const FIdentifierLine& Line, const uLang::CUTF8String& LegacyResolution);

// "(/p:)u@File.verse:3:1" of "union (/p:)u@File.verse:3:1"
const char* SkipDefinitionKind(const char* Definition);
