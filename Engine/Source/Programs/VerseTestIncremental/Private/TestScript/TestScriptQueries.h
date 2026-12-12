// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ParseQueries.h"
#include "Compiler/ScopeQueries.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"
#include "TestScript/TestScriptResult.h"

#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// The text an assert_valid_syntax or assert_syntax_error parses: the string literals of a clause of the script, joined.
// The output is empty if the node is not a clause of string literals.
void TestAssertTextQuery(IQueryContext& Context, FOutputHandleUntyped OutHandle, SVstNodeRef ClauseRef);

struct FTestAssertBody
{
	// The packages of the environment the body can use, then the body's
	TQueryHandle<FDesugaredProject> Project;

	// The body, the one snippet of its package
	TQueryHandle<FDesugaredSnippet> Snippet;

	// The scope of the body: a snippet in the root module of its package
	TQueryHandle<FScope> Scope;
};
NESS_REFLECT_STRUCT(, FTestAssertBody, void, Project, Snippet, Scope);

// The project the Legacy runner makes of the body of an assert_valid or assert_semantic_error, the last clause of the macro at
// MacroRef in the script. The body is the one snippet of a package of its own. The package is beside the built-in package of
// Environment and depends on it, or on every package of Environment if bDependsOnLibrary.
void TestAssertBodyQuery(IQueryContext& Context, TOutputHandle<FTestAssertBody> OutHandle, SVstNodeRef MacroRef, TQueryHandle<FDesugaredProject> Environment, bool bDependsOnLibrary);

// What analyzing the body of an assert_semantic_error reports, in the project TestAssertBodyQuery makes of it
void TestSemanticAssertQuery(IQueryContext& Context, TOutputHandle<FSnippetGlitches> OutHandle, SVstNodeRef MacroRef, TQueryHandle<FDesugaredProject> Environment, bool bDependsOnLibrary);

// Runs the asserts of the .versetest file at Path that the parser alone decides:
// assert_valid_syntax, assert_syntax_error and assert_roundtrip.
// If Environment is not null, also each assert_semantic_error, against the packages of Environment. Its codes are compared
// in no order. One whose body has a vpackage, vmodule, snippet or script macro is not run.
// An assert is a top-level macro. Those inside toggle_compile_features are not run.
// If bIdentifiers, also the identifier dump of the body of each assert_semantic_error that is run and of each assert_valid
// with no arguments and no such macro. An assert_valid is not run: its body is built for the dump alone.
void TestScriptQuery(IQueryContext& Context, TOutputHandle<FTestScriptResult> OutHandle, uLang::CUTF8String Path, TLazyQueryHandle<FDesugaredProject> Environment, bool bIdentifiers);
