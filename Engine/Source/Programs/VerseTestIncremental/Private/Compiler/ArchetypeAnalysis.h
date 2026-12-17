// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// An archetype, `c{..}`: the macro call whose name is a type, as AnalyzeTypeMacroCall, AnalyzeMacroCall_InstantiateClass,
// AnalyzeArchetypeInstantiation and AnalyzeArchetypeDefinitionArgument of the legacy analyzer.

// As SDataMemberInfo
struct FDataMemberInfo
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDefinition> Member;

	// The class of the super class chain the member is of, or that has the interface the member is of
	TQueryHandle<FDefinition> MemberClass;

	// The member has no value
	bool bNeedsToBeInitialized = false;
};
NESS_REFLECT_STRUCT(, FDataMemberInfo, void, Member, MemberClass, bNeedsToBeInitialized);

// As SDataMemberIndex
struct FDataMemberIndex
{
	static constexpr bool bUsesPackedSerializer = true;

	// In the order of the walk: an argument names the first of its name
	TOffsetArray<FDataMemberInfo> DataMemberInfos;

	// A class on the walk, a member of one or what a member overrides is not handled
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FDataMemberIndex, void, DataMemberInfos, bNotHandled);

// The data members an archetype of Class may give, and which of them it must: as PopulateArchetypeInstantiationMemberIndex
// of the legacy compiler. Class: the definition of a class or struct of Project that is no parametric type.
// Those of the class, of each class up its super class chain and of the interfaces of each, but one that a member found
// before it overrides. It reads the members of each class and the override links of the data members, and no value.
void ArchetypeInstantiationMemberIndexQuery(IQueryContext& Context, TOutputHandle<FDataMemberIndex> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class);

// As AnalyzeTypeMacroCall (LSA:20509-20592): MacroCall, whose name is analyzed to NameNode, a node of the tree whose type is
// a type of types. Of the SExprArgs it reads whether the archetype is the value of a leaderboard, which none analyzed here
// is. ClauseIndex: the clause the archetype is, the second of `p(int){..}`, whose name is the call of `p` the first
// clause is the argument of. False if not handled.
[[nodiscard]] bool AnalyzeTypeMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode, const FExprCtx& ExprCtx, int32& OutNode, int32 ClauseIndex = 0);
