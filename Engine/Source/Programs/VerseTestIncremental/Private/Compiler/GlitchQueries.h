// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchRecord.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ParseQueries.h"
#include "Compiler/ScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"

namespace VerseInc
{
class CExpressionBase;
}

// A glitch as the query that found it reports it. It says which node, not where the node is in the text.
struct FGlitch
{
	// A VerseLegacy::EDiagnostic
	uint16 Id = 0;

	// Empty for the diagnostic's own text
	uLang::CUTF8String Message;

	// The node it is reported on, null if it has none
	SVstNodeRef Node;
};
NESS_REFLECT_STRUCT(, FGlitch, void, Id, Message, Node);

// What one query reported. It is the metadata of the query's output, which has none if the query reported nothing.
struct FGlitchList
{
	TArray<FGlitch> Glitches;
};
NESS_REFLECT_STRUCT(, FGlitchList, void, Glitches);

// Adds a glitch on Node, as AppendGlitch of the legacy analyzer. Node's Vst node is not opened.
// An empty Message is the diagnostic's own text.
void ReportGlitch(FGlitchList& List, const VerseInc::CExpressionBase& Node, VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message = uLang::CUTF8String());

// Finalizes Handle with Value, and with List as its metadata unless List has nothing.
template <typename T>
void FinalizeWithGlitches(const TOutputHandle<T>& Handle, T&& Value, FGlitchList&& List)
{
	if (List.Glitches.IsEmpty())
	{
		Handle.Finalize(MoveTemp(Value));
	}
	else
	{
		Handle.FinalizeWithMetadata(MoveTemp(Value), MoveTemp(List));
	}
}

struct FSnippetGlitches
{
	// What parsing and desugaring reported, then what the analysis of each top-level member did, in source order
	TArray<FGlitchRecord> Glitches;
};
NESS_REFLECT_STRUCT(, FSnippetGlitches, void, Glitches);

// Every glitch of Snippet, whose scope is Scope, which is not read. Each has its place in the text.
// It asks for the analysis of each top-level member and reads only its glitch list, not its result.
// It opens the Vst only if a list has something.
// So far of the members only the value of a data definition.
void SnippetGlitchesQuery(IQueryContext& Context, TOutputHandle<FSnippetGlitches> OutHandle, TQueryHandle<FDesugaredSnippet> Snippet, TLazyQueryHandle<FScope> Scope);
