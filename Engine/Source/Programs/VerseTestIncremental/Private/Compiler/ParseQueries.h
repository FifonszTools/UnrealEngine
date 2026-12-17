// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/GlitchRecord.h"
#include "Compiler/VstSerializer.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

// What the parser reads besides the text. Both come from the snippet's package.
struct FParseSettings
{
	static constexpr bool bUsesPackedSerializer = true;

	uint32 VerseVersion = 0;
	uint32 UploadedAtFNVersion = 0;
};
NESS_REFLECT_STRUCT(, FParseSettings, void, VerseVersion, UploadedAtFNVersion);

// A top-level node of a snippet
struct FParsedMember
{
	// A snippet of its own that has the path, and the node as its only child. A script snippet is one member, with every node.
	// TODO: the rows of the nodes are those of the file, so a line added above the member changes it. Make them relative to the member.
	SVstSnippet Vst;
};
NESS_REFLECT_STRUCT(, FParsedMember, void, Vst);

struct FParsedSnippetMember
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FParsedMember> Member;

	// A comment or markup, which is not desugared
	bool bComment = false;
};
NESS_REFLECT_STRUCT(, FParsedSnippetMember, void, Member, bComment);

// A snippet's top-level nodes and what was reported while producing them. After a failed read or parse it has no members.
struct FParsedSnippet
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Path;

	// Vst::Snippet::_bScript
	bool bScript = false;

	// In the order of the snippet. One that is still in the snippet after an edit keeps its handle.
	TOffsetArray<FParsedSnippetMember> Members;

	TOffsetArray<FGlitchRecord> Glitches;

	bool HasErrors() const;
};
NESS_REFLECT_STRUCT(, FParsedSnippet, void, Path, bScript, Members, Glitches);

// A node of a top-level member of a parsed snippet. Null if Member is null.
struct SVstNodeRef
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FParsedMember> Member;

	// See SVstSnippet
	uint64 Id = 0;

	// Opens Member. Null for a null ref.
	const VerseLegacy::Verse::Vst::Node* Get() const;
};
NESS_REFLECT_STRUCT(, SVstNodeRef, void, Member, Id);

// The members of InSnippet, whose nodes are moved into them, and its path. No glitches.
// The handles are the calling query's, keyed by the ids the nodes have in InSnippet.
FParsedSnippet SplitSnippet(IQueryContext& Context, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet>& InSnippet);

// Text, parsed as the snippet at Path. Text is raw bytes: a file's, as IQueryContext::ReadFile gives them, or any other.
// An empty handle is text that could not be read, which is an error, as is UTF-16. A handle with no bytes is empty text.
// The output has a handle per top-level node.
// Parser only: no toolchain injections or Vst filters run.
void ParseSnippetQuery(IQueryContext& Context, TOutputHandle<FParsedSnippet> OutHandle, TQueryHandleUntyped Text, uLang::CUTF8String Path, FParseSettings Settings);
