// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Templates/FunctionFwd.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The arms of a `case` over a union, `u.A(X : int) => ..`: what AnalyzeMacroCall_Case of the legacy analyzer does of an arm
// whose pattern is a variant.

// As SCasePayloadSubExpr: an argument of the pattern of an arm
struct FCasePayloadSubExpr
{
	// The argument is a definition
	bool bIsBinding = false;

	// As BindingDef->_DataMember: the local the argument defines, null of none
	TQueryHandle<FDefinition> Binding;

	// The type of Binding, null of none
	TQueryHandle<FType> BindingType;

	// The binding has the type of what it binds, as a BindingType that is unknown in the legacy analyzer
	bool bHasPayloadType = false;

	// The annotation of the binding reported an error
	bool bAnnotationError = false;

	// As BindingDef: the definition of Binding, a node of the tree, -1 of none
	int32 BindingNode = -1;

	// What the payload is compared with: the argument that is no definition, the value of one that is. Null of none.
	const VerseInc::CExpressionBase* ValueExpr = nullptr;

	// ValueExpr analyzed, a node of the tree, -1 until it is
	int32 ValueNode = -1;

	// The argument
	const VerseInc::CExpressionBase* Argument = nullptr;
};

// An arm of a `case`
struct FVariantArm
{
	// As ArmBindingScopes: the scope of the bindings and of the result, a scope of the tree, -1 of an arm with none
	int32 Scope = -1;

	// As ArmPayloadSubExprs
	TArray<FCasePayloadSubExpr> SubExprs;

	// The pattern, null of an arm that is no `Pattern => Result`: of a pattern with a binding what is called
	const VerseInc::CExpressionBase* Domain = nullptr;

	bool HasValueSubExpr() const;
	bool HasBinding() const;
};

// What a `case` over a union reads of the union
struct FCaseUnion
{
	// As UnionValueType: null where the value is no union. Type: the union, of a parametric union the instance the value is of.
	TQueryHandle<FDefinition> Union;
	TQueryHandle<FType> Type;

	// As RemainingVariants and bUnionIsOpen
	TArray<TQueryHandle<FDefinition>> RemainingVariants;
	bool bIsOpen = false;

	// As KnownVariantPayloads and KnownBindingPayloadVariants
	TArray<uLang::CUTF8String> KnownVariantPayloads;
	TArray<uLang::CUTF8String> KnownBindingPayloadVariants;
};

// Of Arm, an arm of a `case` whose pattern is a call: the scope of the arm in CaseScope, as ArmBindingScopes, with the
// bindings of the pattern as its locals, as DeclareBindingFromArg makes them (LSA:17642-17687), and the result of the arm in
// it. What else is under the pattern is in CaseScope. CollectChild: as of CollectCaseLocals.
void CollectVariantArmLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprFunctionLiteral& Arm, int32 CaseScope, TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild);

// Of Arm, an arm of a `case` whose value is no union: the legacy analyzer makes no scope and no binding of such an arm, so
// the scope the collection made is dissolved into that of the `case`, and its bindings are not made
void DissolveVariantArmScope(FExpressionAnalysis& Analysis, FVariantArm& Arm);

// As UnionValueType, RemainingVariants and bUnionIsOpen (LSA:18065-18074) of ValueNormalType, a union. False if not handled.
[[nodiscard]] bool GetCaseUnion(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& ValueNormalType, FCaseUnion& OutUnion);

// As the body of the loop of DeclareVariantArmBindings (LSA:17710-17745) of Callback, an arm of a `case` over a union whose
// pattern is a call: the arguments of the pattern, and its bindings with their types. ValueVar: the value of the `case`, of
// ValueType and of Union. False if not handled.
[[nodiscard]] bool DeclareVariantArmBindings(FExpressionAnalysis& Analysis, const VerseInc::CExprFunctionLiteral& Callback, const TQueryHandle<FDefinition>& ValueVar,
	const TQueryHandle<FType>& ValueType, const FCaseUnion& Union, FVariantArm& Arm);

// As _Union of the variant Node is of: Node, a node of the tree, is a variant or the value of a union. Of a variant found in
// an instance of a parametric union, the instance.
TQueryHandle<FType> GetVariantUnionType(FExpressionAnalysis& Analysis, int32 Node);

// The variant a pattern is of, as PatternVariant (LSA:18251-18271): CaseDomain, a node of the tree, is the value of a union
// or a variant. Null of any other.
TQueryHandle<FDefinition> GetPatternVariant(const FAnalyzedExpression& Tree, int32 CaseDomain);

// As RefineResultType of a CExprUnionLiteral (LSA:18218-18222): CaseDomain, a node of the tree that is a variant, has the
// type of its union
void RefineVariantResultType(FExpressionAnalysis& Analysis, int32 CaseDomain);

// As ResolveVariantArmPayloads (LSA:17750-17915) of Callback, an arm whose pattern, CaseDomain, a node of the tree, is of
// PatternVariant, a variant of the union of the value. False if not handled.
[[nodiscard]] bool ResolveVariantArmPayloads(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& PatternVariant, int32 CaseDomain, const VerseInc::CExprFunctionLiteral& Callback,
	const FExprCtx& ExprCtx, const TQueryHandle<FDefinition>& ValueVar, const TQueryHandle<FType>& ValueType, FVariantArm& Arm, FCaseUnion& Union);

// As the tag of the value compared with the variant (LSA:18484-18486): ValueUse, a node of the tree, becomes its tag, and
// OutCaseDomain is PatternVariant, both of the type of ValueUse. ArmSource: the arm.
void AddVariantTagOperands(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& PatternVariant, const VerseInc::SAstNodeId& ArmSource, int32& ValueUse, int32& OutCaseDomain);

// As EmitVariantArmValueMatches (LSA:17918-17980): of each argument of the pattern of Callback that has a value, the
// comparison of the payload of PatternVariant, or of its element, with the value, a node of the tree. ValueVar: the value of
// the `case`, of ValueType. bIsLast: each is `<>`. False if not handled.
[[nodiscard]] bool EmitVariantArmValueMatches(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& PatternVariant, const FVariantArm& Arm, const VerseInc::CExprFunctionLiteral& Callback,
	const TQueryHandle<FDefinition>& ValueVar, const TQueryHandle<FType>& ValueType, bool bIsLast, TArray<int32>& OutComparisons);

// As WrapPayloadWithBindingInits (LSA:18105-18114): Body, a node of the tree, after the definitions of the bindings of Arm,
// in a block; Body itself of an arm with no binding. ArmSource: the arm.
int32 WrapPayloadWithBindingInits(FExpressionAnalysis& Analysis, const FVariantArm& Arm, const VerseInc::SAstNodeId& ArmSource, int32 Body);
