// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/LookupQueries.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// `using{..}` in a body

// As AnalyzeMacroCall_Using of a `using` that is in no module and no snippet (LSA:7721-7876, 7990): what it reports, and
// the CExprUsing as OutNode. A local it names is an instance of the scope the `using` is written in, which the row the
// collection made of the `using` then has. False if not handled.
[[nodiscard]] bool AnalyzeMacroCall_Using(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode);

// As what CScope::ResolveDefinition finds of Name through the `using` instances of Scope, a scope of the tree or -1, and
// of the scopes around it (LegacySemanticScope.cpp:574-594): the members of the name the type of each instance has, the
// instances of the nearest scope first. Those of the `using`s the analysis has come to: a name written before a `using`
// is not found through it. OutUsings, where it is not null: the row of the `using` each is found through. False if not
// handled.
[[nodiscard]] bool FindUsingInstanceMembers(FExpressionAnalysis& Analysis, int32 Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier,
	TArray<TQueryHandle<FDefinition>>& OutDefinitions, TArray<int32>* OutUsings);

// Whether an instance of a `using` that is visible from Scope has a member of Name. True too where that is not handled.
bool MayNameUsingInstanceMember(FExpressionAnalysis& Analysis, int32 Scope, const uLang::CUTF8String& Name);

// As the context ResolveIdentifierToDefinitions gives an identifier whose definition is found through a `using` instance
// (LSA:13172-13184): an identifier of the instance. Definitions: what the lookup of Identifier with Qualifier found, after
// its filters. OutContextNode: -1 where the identifier has no such context. False if not handled.
[[nodiscard]] bool MakeUsingInstanceContext(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const FQualifier& Qualifier,
	const TArray<TQueryHandle<FDefinition>>& Definitions, int32& OutContextNode);
