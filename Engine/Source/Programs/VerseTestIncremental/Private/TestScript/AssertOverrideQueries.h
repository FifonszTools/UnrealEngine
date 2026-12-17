// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/GlitchRecord.h"
#include "NessCtti.h"
#include "QueryEngine/NessCoreBindings.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"
#include "TestScript/TestScriptResult.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Memory/MemoryView.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringView.h"

// An entry of the override file: a line of a test script that the queries read as another
struct FAssertOverride
{
	static constexpr bool bUsesPackedSerializer = true;

	// Relative to the directory of the test scripts, with `/` between directories
	FOffsetString Script;

	// 1-based
	int32 Line = 0;

	// The line as the script has it and as the queries read it, each with no line ending
	FOffsetString OldLine;
	FOffsetString NewLine;

	EAssertOverrideReason Reason = EAssertOverrideReason::None;
};
NESS_REFLECT_STRUCT(, FAssertOverride, void, Script, Line, OldLine, NewLine, Reason);

struct FAssertOverrides
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<FAssertOverride> Entries;

	// What is wrong with the file, each at its line. An entry that has one is not in Entries.
	TOffsetArray<FGlitchRecord> Glitches;
};
NESS_REFLECT_STRUCT(, FAssertOverrides, void, Entries, Glitches);

// The entries of the override file at Path. None of a file that cannot be read.
// An entry is four lines: `# <reason>: <words>`, `@ <script>:<line>`, `- <old line>`, `+ <new line>`. Between entries, a line
// that is empty or starts with `#` is a comment. Each of the two lines starts with the head of an assert_semantic_error or
// an assert_valid, its name and its clause in parentheses, and the new line has what the old line has after it. The new
// line of an `order` entry is the old line with its codes, each a number, in another order.
void AssertOverridesQuery(IQueryContext& Context, TOutputHandle<FAssertOverrides> OutHandle, uLang::CUTF8String Path);

// The entries of Overrides for one script, whatever the case they spell it in, with no glitches
void ScriptAssertOverridesQuery(IQueryContext& Context, TOutputHandle<FAssertOverrides> OutHandle, TQueryHandle<FAssertOverrides> Overrides, uLang::CUTF8String Script);

// The bytes of the script at Path with the line of each entry of Overrides replaced by its new line.
// An entry whose old line is not at its line replaces nothing.
void TestScriptTextQuery(IQueryContext& Context, FOutputHandleUntyped OutHandle, uLang::CUTF8String Path, TQueryHandle<FAssertOverrides> Overrides);

// The lines of Text, each with no line ending. A byte order mark is not of the first line.
TArray<uLang::CUTF8StringView> SplitLines(FMemoryView Text);

// The old line of Entry is at its line of Lines, byte for byte
bool IsOldLineAt(const TArray<uLang::CUTF8StringView>& Lines, const FAssertOverride& Entry);

// "assert_valid -> assert_semantic_error(3588)": the head of the old line of Entry, and that of its new line
uLang::CUTF8String DescribeAssertHeadChange(const FAssertOverride& Entry);
