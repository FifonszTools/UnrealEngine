// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"

#include "HAL/Platform.h"
#include "Templates/FunctionFwd.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class FQueryRegistration;
class IQueryContext;

// `spawn{..}`, `sync{..}`, `race{..}`, `rush{..}` and `branch{..}`, as AnalyzeMacroCall_Spawn, AnalyzeMacroCall_Sync,
// AnalyzeMacroCall_Race, AnalyzeMacroCall_Rush and AnalyzeMacroCall_Branch of the legacy analyzer

// The built-in macros of concurrency
enum class EConcurrencyMacro : uint8
{
	None,
	Spawn,
	Sync,
	Race,
	Rush,
	Branch,
};

// The data of the analysis of these macros. AddExpressionAnalysis adds it.
void AddConcurrencyAnalysis(FQueryRegistration& Registration);

// Which of the macros MacroCall is by its name: the word with no qualifier and no context
EConcurrencyMacro GetConcurrencyMacro(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall);

// The word of Macro, as _InnateMacros has it. Macro is not None.
const uLang::CUTF8String& GetConcurrencyMacroWord(IQueryContext& Context, EConcurrencyMacro Macro);

// The scopes of MacroCall, the call of Macro written in Scope, into the tree, as the analysis of the macro enters them: the
// capture scope of a `spawn` or a `branch` and the code block of several expressions in it, and the scope of each
// expression of a `sync`, a `race` or a `rush`. CollectChild: collects what is under a node that is analyzed as any
// expression, in a scope.
void CollectConcurrencyLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, EConcurrencyMacro Macro, int32 Scope,
	TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild);

// As InstantiateTaskType (LSA:23777-23805) and CSemanticProgram::InstantiateTaskType: `task(TypeArgument)`, the result
// type of the async macro MacroCall. The unknown type, with what is reported, where there is no `task` function.
// False if not handled.
[[nodiscard]] bool InstantiateTaskType(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const TQueryHandle<FType>& TypeArgument, TQueryHandle<FType>& OutType);

// As AnalyzeMacroCall_Spawn (LSA:20316-20391), AnalyzeMacroCall_Sync, AnalyzeMacroCall_Rush and AnalyzeMacroCall_Race
// (LSA:20770-20795) and AnalyzeMacroCall_Branch (LSA:20798-20832), of MacroCall, the call of Macro. False if not handled.
[[nodiscard]] bool AnalyzeConcurrencyMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, EConcurrencyMacro Macro, const FExprCtx& ExprCtx, int32& OutNode);
