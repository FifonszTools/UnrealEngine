// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/ParseQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

// The build params that VerseLegacy::HackVerseVMFilter reads.
struct FVstFilterSettings
{
	static constexpr bool bUsesPackedSerializer = true;

	bool bTargetVerseVM = true;
	bool bUObjectLeniency = false;
	bool bQualifyIdentifiers = false;
};
NESS_REFLECT_STRUCT(, FVstFilterSettings, void, bTargetVerseVM, bUObjectLeniency, bQualifyIdentifiers);

// What the VM filter makes of one member of a snippet
struct FFilteredMember
{
	static constexpr bool bUsesPackedSerializer = true;

	// The member itself if the filter does not change it. A filter macro is replaced by what is in it: none, one or several.
	TOffsetArray<FParsedSnippetMember> Members;

	TOffsetArray<FGlitchRecord> Glitches;
};
NESS_REFLECT_STRUCT(, FFilteredMember, void, Members, Glitches);

// The VM filter applied to Member, which is not a comment.
void FilterMemberQuery(IQueryContext& Context, TOutputHandle<FFilteredMember> OutHandle, TQueryHandle<FParsedMember> Member, FVstFilterSettings Settings);

// The parsed snippet with the VM filter applied to each member, and the glitches of both.
// If Parsed has errors the filter does not run, and the output is Parsed's.
// Only for packages whose scope is not PublicUser; the caller decides.
void FilterSnippetQuery(IQueryContext& Context, TOutputHandle<FParsedSnippet> OutHandle, TQueryHandle<FParsedSnippet> Parsed, FVstFilterSettings Settings);
