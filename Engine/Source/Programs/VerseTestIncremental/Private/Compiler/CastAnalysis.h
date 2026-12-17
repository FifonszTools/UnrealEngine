// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/QueryHandle.h"

#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// A type that is called on a value, `c[X]`, `c(X)` and `int(X)`: as AnalyzeInvokeType of the legacy analyzer.

// As AssertConstrain(Type, _Program->_typeType) of MaybeFunctionTypes (LSA:23544), of Type, a type of types: it changes
// nothing but a flow type of the analysis. False if not handled.
[[nodiscard]] bool AssertConstrainToTypeType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type);

// As AnalyzeInvokeType (LSA:15852-16046): Invocation, a call whose callee is analyzed to CalleeNode, a node of the tree
// whose type, a reference read, denotes NegativeType and PositiveType (MaybeFunctionTypes). OutNode is the CExprInvokeType
// that takes the place of the call. False if not handled.
[[nodiscard]] bool AnalyzeInvokeType(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, int32 CalleeNode, const TQueryHandle<FType>& NegativeType,
	const TQueryHandle<FType>& PositiveType, const FExprCtx& ExprCtx, int32& OutNode);
