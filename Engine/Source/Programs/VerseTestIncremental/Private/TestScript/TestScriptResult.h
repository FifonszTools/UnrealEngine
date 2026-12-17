// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/GlitchRecord.h"
#include "Compiler/IdentifierLine.h"
#include "NessCtti.h"
#include "QueryEngine/NessCoreBindings.h"
#include "QueryEngine/OffsetPtr.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// Why the queries read the line of an assert as its entry in the override file has it
enum class EAssertOverrideReason : uint8
{
	// The assert has no entry
	None,

	// What the script expects comes from the phases of the legacy compiler
	Phase,

	// The queries differ from the legacy compiler by a decision
	Decided,

	// The same codes, in the order of their places
	Order,
};
NESS_REFLECT_ENUM(, EAssertOverrideReason, None, Phase, Decided, Order);

// "phase", "decided", "order": the reason as the override file names it, empty for None
const char* ToString(EAssertOverrideReason Reason);

// What one assert of a test script did. The Legacy runner and the query runner both record it.
struct FTestAssertResult
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Macro;

	// Where the macro starts
	uint32 Row = 0;
	uint32 Column = 0;

	bool bPassed = false;

	// What the code under test reported
	TOffsetArray<FGlitchRecord> Glitches;

	// assert_roundtrip: the clause as printed
	FOffsetString Printed;

	// The query runner's: the reason of the entry of the override file that replaces the assert's line
	EAssertOverrideReason Override = EAssertOverrideReason::None;

	// The query runner's: the entry moves what the body has on the assert's line
	bool bOverrideMovesBody = false;

	// The query runner's, of an assert with a `phase` or `decided` entry that does not pass: the glitches whose codes the
	// new line does not list, a code it lists counted as often as it lists it
	TOffsetArray<FGlitchRecord> Unlisted;

	// Of an assert_valid that built: the kinds of use its build tracked, by the runner's names of the metadata
	TOffsetArray<FOffsetString> Uses;

	// Of an assert_valid that built: the runner's errors of the kinds of use its arguments expect otherwise. It fails with one.
	TOffsetArray<FOffsetString> Errors;

	// The query runner's, of an assert_valid and an assert_semantic_error: the checks of the body that are not made
	// (FSnippetGlitches::NotHandled). Whether the assert passes is not changed by one.
	TOffsetArray<FOffsetString> NotHandled;

	// The query runner's, of an assert with a `phase` or `decided` entry: the head of the line the script has and that of the
	// line the entry replaces it with, "assert_valid -> assert_semantic_error(3588)"
	FOffsetString OverrideChange;
};
NESS_REFLECT_STRUCT(, FTestAssertResult, void, Macro, Row, Column, bPassed, Glitches, Printed, Override, bOverrideMovesBody, Unlisted, Uses, Errors, NotHandled, OverrideChange);

// The identifier dump of the body of one assert_valid or assert_semantic_error
struct FTestBodyIdentifiers
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Macro;

	// Where the macro starts
	uint32 Row = 0;
	uint32 Column = 0;

	TOffsetArray<FIdentifierLine> Lines;

	// The Legacy runner's: its build of the body reported an error
	bool bHasErrors = false;
};
NESS_REFLECT_STRUCT(, FTestBodyIdentifiers, void, Macro, Row, Column, Lines, bHasErrors);

struct FTestScriptResult
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Path;

	// What the script itself reported, outside its asserts
	TOffsetArray<FGlitchRecord> Glitches;

	// The query runner's: each entry of the override file for the script that does not fit it
	TOffsetArray<FGlitchRecord> OverrideGlitches;

	// In the order they ran
	TOffsetArray<FTestAssertResult> Asserts;

	// The bodies whose identifiers were dumped, in the order they ran. None unless the run asks for them.
	TOffsetArray<FTestBodyIdentifiers> Bodies;
};
NESS_REFLECT_STRUCT(, FTestScriptResult, void, Path, Glitches, OverrideGlitches, Asserts, Bodies);
