// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"

#include "HAL/Platform.h"
#include "Templates/Function.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// A type former that is a value in an expression: `[]t`, `[k]t`, `?t`, `t->u`, `tuple(..)`, `subtype(t)` and those with
// constraints, `generator(t)`. As AnalyzeArrayTypeFormer, AnalyzeMapTypeFormer, AnalyzeOptionTypeFormer, AnalyzeArrow,
// AnalyzeTupleType, AnalyzeSubtype and AnalyzeGeneratorTypeFormer of the legacy analyzer. Each operand is analyzed as an
// expression whose result is used as a type, a node of the tree, and the type of the former is the type of types of what
// the former denotes, which is made where a former in type position makes it (TypeExpressionQueries.h).

// As ETypeTypesTag
enum class ETypeTypesTag : uint8
{
	Function,
	Type,
	NotFunction,
	Error
};

// As STypeTypes: what an analyzed expression denotes where a type is written
struct FTypeTypes
{
	ETypeTypesTag Tag = ETypeTypesTag::NotFunction;
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;
	FEffectSet Effects;
	Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None;
};

// As MaybeFunctionTypes (LSA:23539-23615) of Node, a node of the tree. False if not handled.
[[nodiscard]] bool MaybeFunctionTypes(FExpressionAnalysis& Analysis, int32 Node, FTypeTypes& OutTypes);

// As MaybeFunctionTypes of a type (LSA:23539-23595). False if not handled.
[[nodiscard]] bool MaybeFunctionTypes(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type, FTypeTypes& OutTypes);

// As GetTypeTypes (LSA:23627-23635): one that is no type is reported, ErrSemantic_ExpectedType. False if not handled.
[[nodiscard]] bool GetTypeTypes(FExpressionAnalysis& Analysis, int32 Node, FTypeTypes& OutTypes);

// As GetFunctionTypes (LSA:23616-23624): one that is no type and no function is reported, ErrSemantic_ExpectedType. False if
// not handled.
[[nodiscard]] bool GetFunctionTypes(FExpressionAnalysis& Analysis, int32 Node, FTypeTypes& OutTypes);

// The value domain of Definition, a local, analyzed as the legacy analyzer analyzes the type of a data definition
// (LSA:21779-21802): as an expression whose result is used as a type, with the local among the definitions the analysis is
// in, and what it denotes by GetFunctionTypes. Of what is no type, which is reported, the types are the unknown type.
// OutNode: the analyzed value domain, which the node of the definition takes as its value domain. False if not handled.
[[nodiscard]] bool AnalyzeValueDomainExpression(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& ValueDomain, const TQueryHandle<FDefinition>& Definition, const FExprCtx& ExprCtx,
	FTypeTypes& OutTypes, int32& OutNode);

// The definitions the identifiers at and under Node mean, each once, as VisitAllDefinitions of an analyzed node
// (LSA:1225-1276). False if not handled.
[[nodiscard]] bool ListNamedDefinitions(const FAnalyzedExpression& Tree, int32 Node, TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>>& OutDefinitions);

// As the last task of AnalyzeDataDefinition (LSA:22405-22423), of Definition, a local with no access specifier whose node is
// DefinitionNode and whose analyzed value domain is ValueDomainNode: where the value domain is of a function type, each
// definition it names is one the local depends on, and one that is less accessible than the local is reported
// (DetectInaccessibleDependency, LSA:1291-1373). False if not handled.
[[nodiscard]] bool RequireAccessibleValueDomain(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const TQueryHandle<FDefinition>& Definition, int32 ValueDomainNode);

// The type former Node is. False if not handled.
[[nodiscard]] bool AnalyzeArrayTypeFormer(FExpressionAnalysis& Analysis, const VerseInc::CExprArrayTypeFormer& Former, const FExprCtx& ExprCtx, int32& OutNode);
[[nodiscard]] bool AnalyzeMapTypeFormer(FExpressionAnalysis& Analysis, const VerseInc::CExprMapTypeFormer& Former, const FExprCtx& ExprCtx, int32& OutNode);
[[nodiscard]] bool AnalyzeOptionTypeFormer(FExpressionAnalysis& Analysis, const VerseInc::CExprOptionTypeFormer& Former, const FExprCtx& ExprCtx, int32& OutNode);
[[nodiscard]] bool AnalyzeArrow(FExpressionAnalysis& Analysis, const VerseInc::CExprArrow& Arrow, const FExprCtx& ExprCtx, int32& OutNode);

// As the head of AnalyzeInvocation (LSA:16487-16531): which type former Invocation is, a call whose callee is the word of
// one. None where a definition has the word of a constrained subtype: it is then a call of that.
ETypeFormerCall GetTypeFormerCall(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation);

// Invocation as the type former TypeFormer: `tuple(..)`, a subtype or `generator(..)`. False if not handled.
[[nodiscard]] bool AnalyzeTypeFormerCall(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, ETypeFormerCall TypeFormer, const FExprCtx& ExprCtx, int32& OutNode);

// Whether the legacy analyzer reports nothing of the names in MacroCall, a `type{..}` in the type of a local that
// AnalyzeTypeExpression has analyzed in TypeScope, beside what that analysis reports: of the function type of
// `type{_(:t):u}` the types of the parameters and the return type, of `type{X:t where ..}` the type of the definition.
// AreUsesHandled: that of a type expression in it. False also where that is not known.
[[nodiscard]] bool AreTypeMacroUsesHandled(FExpressionAnalysis& Analysis, const FTypeExpressionScope& TypeScope, const VerseInc::CExprMacroCall& MacroCall,
	TFunctionRef<bool(const VerseInc::CAstNode&)> AreUsesHandled);

// The defaults of the parameters of the function of each `type{_(..):t}` at and under Node, the type of a local that
// AnalyzeTypeExpression has analyzed in TypeScope: what the legacy analyzer reports of each, into OutGlitches. False if
// not handled.
[[nodiscard]] bool AnalyzeTypeMacroDefaults(FExpressionAnalysis& Analysis, const FTypeExpressionScope& TypeScope, const VerseInc::CAstNode& Node, FGlitchList& OutGlitches);
