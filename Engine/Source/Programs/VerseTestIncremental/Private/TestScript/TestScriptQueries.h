// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ParseQueries.h"
#include "Compiler/ScopeQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"
#include "TestScript/AssertOverrideQueries.h"
#include "TestScript/TestScriptResult.h"

#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// The text an assert_valid_syntax or assert_syntax_error parses: the string literals of a clause of the script, joined.
// The output is empty if the node is not a clause of string literals.
void TestAssertTextQuery(IQueryContext& Context, FOutputHandleUntyped OutHandle, SVstNodeRef ClauseRef);

struct FTestAssertBody
{
	static constexpr bool bUsesPackedSerializer = true;

	// The packages of the environment the body can use, then those of Packages
	TQueryHandle<FDesugaredProject> Project;

	// The body's own, then one per `vpackage` of the body
	TOffsetArray<TQueryHandle<FDesugaredPackage>> Packages;

	// Of each of Packages, the place of the macro that makes it: where a glitch on the package is. With no Id or Message.
	TOffsetArray<FGlitchRecord> PackagePlaces;

	// What the Legacy runner reports of the macros of the body, each with its place
	TOffsetArray<FGlitchRecord> Glitches;

	// The body has a macro no query makes a snippet of: an assert that is evaluated, in a `snippet`. Nothing else is set.
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FTestAssertBody, void, Project, Packages, PackagePlaces, Glitches, bNotHandled);

// A snippet the Legacy runner makes of the body of the assert at MacroRef, at Path: of the assert what its body has beside the
// package macros at its top, of a `snippet` what is in it, of a `script` its parameter clause and what is in it.
void TestBodySnippetQuery(IQueryContext& Context, TOutputHandle<FParsedSnippet> OutHandle, SVstNodeRef MacroRef, uLang::CUTF8String Path);

// The project the Legacy runner makes of the body of the assert_valid or assert_semantic_error at MacroRef: the packages,
// modules and snippets of its `vpackage`, `vmodule`, `snippet` and `script` macros, beside the built-in package of Environment,
// or every package of it if bDependsOnLibrary. Its current version is the CurrentFNVersion of the arguments of an assert_valid.
void TestAssertBodyQuery(IQueryContext& Context, TOutputHandle<FTestAssertBody> OutHandle, SVstNodeRef MacroRef, TQueryHandle<FDesugaredProject> Environment, bool bDependsOnLibrary);

// What analyzing the body of an assert_valid or assert_semantic_error reports, in the project TestAssertBodyQuery makes of it:
// the glitches of its macros, of that project and of its packages, then those of each snippet the compiler analyzes, and the
// uses the analysis of each snippet tracked. None for a body that is not handled.
void TestSemanticAssertQuery(IQueryContext& Context, TOutputHandle<FSnippetGlitches> OutHandle, SVstNodeRef MacroRef, TQueryHandle<FDesugaredProject> Environment, bool bDependsOnLibrary);

// Runs the asserts of the .versetest file at Path that the parser alone decides:
// assert_valid_syntax, assert_syntax_error and assert_roundtrip.
// If Environment is not null, also each assert_semantic_error and each assert_valid, against the packages of Environment.
// The glitches of such an assert are in the order of where their ranges begin, then of their codes, and the codes of an
// assert_semantic_error are compared in that order. An assert_valid that reports no glitch passes if the uses its analysis
// tracked are those its arguments expect, and has an error for each that is not. One whose body TestAssertBodyQuery does not
// handle is not run.
// An assert is a top-level macro. Those inside toggle_compile_features are not run.
// If bIdentifiers, also the identifier dump of the body of each of those that is run.
// The script is read with the line of each entry of Overrides, the entries of the override file for it, replaced by the
// entry's new line. An entry that does not fit the script is reported in OverrideGlitches and replaces nothing.
void TestScriptQuery(IQueryContext& Context, TOutputHandle<FTestScriptResult> OutHandle, uLang::CUTF8String Path, TLazyQueryHandle<FDesugaredProject> Environment, bool bIdentifiers,
	TQueryHandle<FAssertOverrides> Overrides);
