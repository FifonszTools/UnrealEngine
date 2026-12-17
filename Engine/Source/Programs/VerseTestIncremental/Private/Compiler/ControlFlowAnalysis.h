// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/ExpressionAnalysis.h"

#include "HAL/Platform.h"
#include "Misc/EnumClassFlags.h"
#include "Templates/FunctionFwd.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// `return`, `defer{..}` and what code a skip leaves unreachable, as AnalyzeReturn, AnalyzeMacroCall_Defer and
// ValidateControlFlow of the legacy analyzer; `not`, `and`, `or`, `option{..}` and `logic{..}`, as AnalyzeLogicalNot,
// AnalyzeBinaryOpLogicalAnd, AnalyzeBinaryOpLogicalOr, AnalyzeMacroCall_Option and AnalyzeMacroCall_Logic; `if`, `loop{..}`
// and `break`, as AnalyzeIf, AnalyzeMacroCall_Loop and AnalyzeBreak; `for` and a range, as AnalyzeMacroCall_For and
// AnalyzeMakeRange.

// As CFunction::IsScriptBody: Function is the function a script snippet's statements are the body of (LSA:4409-4413)
bool IsScriptBody(const TQueryHandle<FDefinition>& Function);

// Return is written in the signature of Function: in the qualifier, in the type of a parameter or in the return type, and
// in no default of a parameter
bool IsInSignature(const TQueryHandle<FDefinition>& Function, const VerseInc::CExprReturn& Return);

// As AnalyzeReturn (LSA:12568-12672). False if not handled.
[[nodiscard]] bool AnalyzeReturn(FExpressionAnalysis& Analysis, const VerseInc::CExprReturn& Return, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode);

// As AnalyzeMacroCall_Defer (LSA:20695-20734). False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_Defer(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeLogicalNot (LSA:17020-17040). False if not handled.
[[nodiscard]] bool AnalyzeLogicalNot(FExpressionAnalysis& Analysis, const VerseInc::CExprLogicalNot& LogicalNot, const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeBinaryOpLogicalAnd (LSA:17043-17075). False if not handled.
[[nodiscard]] bool AnalyzeBinaryOpLogicalAnd(FExpressionAnalysis& Analysis, const VerseInc::CExprShortCircuitAnd& And, const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeBinaryOpLogicalOr (LSA:17078-17120). False if not handled.
[[nodiscard]] bool AnalyzeBinaryOpLogicalOr(FExpressionAnalysis& Analysis, const VerseInc::CExprShortCircuitOr& Or, const FExprCtx& ExprCtx, int32& OutNode);

// The join of the types of two nodes of the tree, as an `or` and the branches of an `if` join them. False if not handled.
[[nodiscard]] bool JoinResultTypes(FExpressionAnalysis& Analysis, int32 Node1, int32 Node2, TQueryHandle<FType>& OutType);

// As AnalyzeMacroCall_Option (LSA:19913-19957). False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_Option(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeMacroCall_Logic (LSA:19961-20004). NameNode: the analyzed name of MacroCall. False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_Logic(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode, const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeIf (LSA:17477-17528). False if not handled.
[[nodiscard]] bool AnalyzeIf(FExpressionAnalysis& Analysis, const VerseInc::CExprIf& If, const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeMacroCall_Loop (LSA:19074-19100). False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_Loop(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeBreak (LSA:11966-12000). False if not handled.
[[nodiscard]] bool AnalyzeBreak(FExpressionAnalysis& Analysis, const VerseInc::CExprBreak& Break, const FExprCtx& ExprCtx, int32& OutNode);

// As IsTypeIterator or IsRangeIterator (LSA:18738-18746): Definition, a filter of an iteration, is `X := A..B`, `X : Domain`
// or `Key -> Value : Domain`, which the iteration goes over
bool IsIterationGenerator(const VerseInc::CExprDefinition& Definition);

// The scopes and the locals of MacroCall, a `for` written in Scope, into the tree, as AnalyzeMacroCall_For enters and makes
// them: the scope of the filters, in it the variables of the iteration, and in it the scope of the body. CollectChild:
// collects what is under a node that is analyzed as any expression, in a scope.
void CollectIterationLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 Scope, bool bDefaultInitializer,
	TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild);

// As AnalyzeMacroCall_For (LSA:18715-18735). False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_For(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeMakeRange (LSA:17390-17411). False if not handled.
[[nodiscard]] bool AnalyzeMakeRange(FExpressionAnalysis& Analysis, const VerseInc::CExprMakeRange& MakeRange, const FExprCtx& ExprCtx, int32& OutNode);

// As ESkipFlags: what kind of jumps in some code skip past the code that follows it
enum class ESkipFlags : uint8
{
	None = 0,
	Break = 1 << 0,
	Return = 1 << 1,
	Suppressed = 1 << 2,

	NonSuppressed = Break | Return,
	All = NonSuppressed | Suppressed
};
ENUM_CLASS_FLAGS(ESkipFlags);

// As SConditionalSkipFlags: the jumps that skip on every path, and those that skip on some
struct FConditionalSkipFlags
{
	ESkipFlags Unconditional = ESkipFlags::None;
	ESkipFlags Conditional = ESkipFlags::None;
};

// As ValidateControlFlow (LSA:23505-23511), of Root, a node of the tree that is analyzed: reports the code no path reaches,
// and OutSkipFlags are the jumps that skip past the end of Root. False if not handled: the tree has a node it has no case for.
[[nodiscard]] bool ValidateControlFlow(FExpressionAnalysis& Analysis, int32 Root, FConditionalSkipFlags& OutSkipFlags);

// Where the last node under Node is written, as GetPosition: the nodes under a node follow it
int32 GetLastPosition(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node);

// The data of the analysis of `first`. AddExpressionAnalysis adds it.
void AddControlFlowAnalysis(FQueryRegistration& Registration);

// `first`, the name of the macro in a package of a version that has it (EnableFirstMacro)
const uLang::CUTF8String& GetFirstMacroWord(IQueryContext& Context);

// As AnalyzeMacroCall_First (LSA:18691-18712). Its scopes and locals are those of a `for` (CollectIterationLocals).
// False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_First(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode);
