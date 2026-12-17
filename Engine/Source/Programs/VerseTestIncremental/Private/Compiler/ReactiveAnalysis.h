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

// Reactive programming: `live` and the value of a `live` definition and of `set live`, as AnalyzeLive and what
// AnalyzeDataDefinition and AnalyzeAssignment_Internal of the legacy analyzer do of a live value; `await{..}` and
// `batch{..}`, as AnalyzeMacroCall_Await and AnalyzeMacroCall_Batch; `upon(..){..}` and `when(..){..}`, as
// AnalyzeMacroCall_Upon and AnalyzeMacroCall_When.

// As IsReactiveProgrammingEnabled (LSA:8799-8802)
bool IsReactiveProgrammingEnabled(IQueryContext& Context);

// As AnalyzeLive (LSA:12558-12566): a `live` that is not the left side of a definition
void AnalyzeLive(FExpressionAnalysis& Analysis, const VerseInc::CExprLive& Live, int32& OutNode);

// The context of the value of a live definition, from RightCtx, the context of the value of any definition (LSA:21933-21939)
FExprCtx WithLiveDefinitionValueEffects(IQueryContext& Context, const FExprCtx& RightCtx);

// The context of the right side of `set live`, from RightExprCtx, the context of the assignment (LSA:23340)
FExprCtx WithLiveAssignmentValueEffects(IQueryContext& Context, const FExprCtx& RightExprCtx);

// The built-in macros of reactive programming
enum class EReactiveMacro : uint8
{
	None,
	Await,
	Batch,
	Upon,
	When,
};

// The data of the analysis of these macros. AddExpressionAnalysis adds it.
void AddReactiveAnalysis(FQueryRegistration& Registration);

// Which of the macros MacroCall is by its name, the word with no qualifier and no context, in a package uploaded at
// UploadedAtFNVersion: the name of a macro the version does not have is looked up as any name (LSA:14700-14729)
EReactiveMacro GetReactiveMacro(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall, uint32 UploadedAtFNVersion);

// The word of Macro, as _InnateMacros has it. Macro is not None.
const uLang::CUTF8String& GetReactiveMacroWord(IQueryContext& Context, EReactiveMacro Macro);

// The scopes of MacroCall, the call of Macro written in Scope, into the tree, as the analysis of the macro enters them: the
// scope of the expressions of an `await` or a `batch`; the scope of the first clause of an `upon` or a `when` and, in it,
// that of the second. CollectChild: collects what is under a node that is analyzed as any expression, in a scope.
void CollectReactiveLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, EReactiveMacro Macro, int32 Scope,
	TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild);

// As AnalyzeMacroCall_Await (LSA:20057-20093), AnalyzeMacroCall_Batch (LSA:20095-20130), and AnalyzeMacroCall_Upon and
// AnalyzeMacroCall_When (LSA:20133-20217), of MacroCall, the call of Macro. False if not handled.
[[nodiscard]] bool AnalyzeReactiveMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, EReactiveMacro Macro, const FExprCtx& ExprCtx, int32& OutNode);
