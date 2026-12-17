// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "QueryEngine/QueryHandle.h"

#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// `InitializerSelf(t)`, the built-in function that stands in for `Self` in the default of an instance data member of a
// class or an interface.

// As ValidateInitializerSelfUse (LSA:16099-16122) of Function, a function GlitchNode names or calls. False if not handled.
[[nodiscard]] bool ValidateInitializerSelfUse(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Function, const VerseInc::CExpressionBase& GlitchNode);

// As ValidateInitializerSelfType (LSA:16135-16162) of Invocation, a call whose callee and argument are analyzed to the
// nodes CalleeNode and ArgumentNode of the tree. False if not handled.
[[nodiscard]] bool ValidateInitializerSelfType(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Invocation, int32 CalleeNode, int32 ArgumentNode);
