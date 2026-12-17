// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHandle.h"

#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

namespace VerseInc
{
class CExpressionBase;
}
class IQueryContext;
enum class EExtensionFieldAccessorKind : uint8;
struct FAnalyzedInvocation;
struct FDefinition;
struct FDesugaredProject;
struct FExpressionAnalysis;
struct FType;

// A call of an extension method, `(Lhs).Name(Rhs)`: the function takes what is on the left of the dot of its callee, or
// `Self` where nothing is, as the first of two arguments. As CreateExtensionArgument and PrependImplicitSelfArgument of
// the legacy analyzer, and what AnalyzeInvocation and ResolveOverloadedCallee do with what they make.

// As _ExtensionFieldAccessorKind of Definition where it is a CFunction, of a function of the source by its signature, and
// Function of any other definition. False if not handled.
[[nodiscard]] bool GetExtensionFieldAccessorKind(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition,
	EExtensionFieldAccessorKind& OutKind);

// The type of what CreateExtensionArgument and PrependImplicitSelfArgument make of a call (LSA:16424-16465): the tuple of
// CalleeContext, what is on the left of the dot of the callee, or else of `Self`, and of Argument, the analyzed argument,
// both nodes of the tree. Null where the callee has no context, -1, and the root no `Self`. False if not handled.
[[nodiscard]] bool GetExtensionArgumentsType(FExpressionAnalysis& Analysis, int32 CalleeContext, int32 Argument, TQueryHandle<FType>& OutType);

// The same, as a node of the tree at the place of Invocation, the call: OutNode is the tuple, -1 where none is made.
// False if not handled.
[[nodiscard]] bool AddExtensionArgument(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Invocation, int32 CalleeContext, int32 Argument, int32& OutNode);

// As the end of AnalyzeInvocation of a callee that is one function (LSA:16960-16978), of Invocation, a call whose callee
// and argument are analyzed: where the callee is an extension method the argument becomes the tuple AddExtensionArgument
// makes, and the callee has no context. False if not handled.
[[nodiscard]] bool UseExtensionArgument(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Invocation, FAnalyzedInvocation& InOutInvocation);
