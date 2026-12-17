// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/LocalFunctionAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AstSerializer.h"
#include "Compiler/BodyFunctionQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ControlFlowAnalysis.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionConflictQueries.h"
#include "Compiler/DefinitionFormAnalysis.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/DefinitionUseChecks.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExpressionAttributeAnalysis.h"
#include "Compiler/FunctionBodyQueries.h"
#include "Compiler/FunctionDefinitionValidationQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ParameterDefaultQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeFormerAnalysis.h"
#include "Compiler/TypePositionValueQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/UsingAnalysis.h"
#include "QueryEngine/QueryContext.h"

#include "Algo/Count.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringView.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

bool IsInControlScopeKind(const FExpressionAnalysis& Analysis)
{
	return Analysis.CurrentScope != -1 && Analysis.Tree.Scopes[Analysis.CurrentScope].Function.Identity.IsZero() && !Analysis.Tree.Scopes[Analysis.CurrentScope].bType;
}

TQueryHandle<FScope> GetLookupScope(FExpressionAnalysis& Analysis, int32 Scope)
{
	const TQueryHandle<FDefinition> Function = Analysis.Tree.FindEnclosingFunction(Scope);
	if (!Function.Identity.IsZero())
	{
		return Analysis.Context.Execute(ScopeQuery, MakeFunctionScopeKey(Function));
	}

	// The scope of the root: the one the outermost function the analysis is in is written in
	TQueryHandle<FScope> Root = Analysis.Scope;
	while (Root.Get()->Kind == EScopeKind::Function && IsLocal(*Root.Get()->Function.Get()))
	{
		Root = Root.Get()->Function.Get()->Scope;
	}
	return Root;
}

// Adds the name of each parameter under Node, what is in the parentheses of a function definition: not the type variables
// of a `where`
static void AddParamDefinitionNames(const VerseInc::CAstNode& Node, TArray<uLang::CUTF8StringView>& Names)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
	{
		if (static_cast<const VerseInc::CExprWhere&>(Node).Lhs())
		{
			AddParamDefinitionNames(*static_cast<const VerseInc::CExprWhere&>(Node).Lhs(), Names);
		}
		return;
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		const VerseInc::CExpressionBase* Element = static_cast<const VerseInc::CExprDefinition&>(Node).Element().Get();
		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			Names.Add(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element)._Symbol.GetText());
		}
		return;
	}
	Node.VisitChildrenLambda([&Names](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		AddParamDefinitionNames(Child, Names);
	});
}

// Whether a node under Node is an identifier with one of Names
static bool NamesAnyOf(const VerseInc::CAstNode& Node, const TArray<uLang::CUTF8StringView>& Names)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && Names.Contains(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText()))
	{
		return true;
	}
	bool bNames = false;
	Node.VisitChildrenLambda([&bNames, &Names](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bNames = bNames || NamesAnyOf(Child, Names);
	});
	return bNames;
}

// The number of identifiers of Name under Node
static int32 CountNames(const VerseInc::CAstNode& Node, const uLang::CUTF8StringView& Name)
{
	int32 Count = Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText() == Name ? 1 : 0;
	Node.VisitChildrenLambda([&Count, &Name](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		Count += CountNames(Child, Name);
	});
	return Count;
}

// The number of identifiers of Name in the types of Node, what is in the parentheses of a function definition: not the
// names the parameters define, and not the defaults
static int32 CountNamesInParamTypes(const VerseInc::CAstNode& Node, const uLang::CUTF8StringView& Name)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Node);
		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		int32 Count = Definition.ValueDomain() ? CountNames(*Definition.ValueDomain(), Name) : 0;
		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation && static_cast<const VerseInc::CExprInvocation&>(*Element).GetArgument())
		{
			Count += CountNamesInParamTypes(*static_cast<const VerseInc::CExprInvocation&>(*Element).GetArgument(), Name);
		}
		else if (Element != nullptr && Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			Count += CountNames(*Element, Name);
		}
		return Count;
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return CountNames(Node, Name);
	}
	int32 Count = 0;
	Node.VisitChildrenLambda([&Count, &Name](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		Count += CountNamesInParamTypes(Child, Name);
	});
	return Count;
}

// Whether Node is a name alone, with nothing on it
static bool IsPlainName(const VerseInc::CAstNode& Node)
{
	return Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && !static_cast<const VerseInc::CExpressionBase&>(Node).HasAttributes()
		&& !static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node).Context() && !static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node).Qualifier();
}

// Whether Node is arithmetic of plain names and numbers, or an operand of it, with nothing on any of them
static bool IsArithmeticOfNames(const VerseInc::CAstNode& Node, bool bOperand)
{
	const VerseInc::EAstNodeType NodeType = Node.GetNodeType();
	if (NodeType == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return bOperand && IsPlainName(Node);
	}
	if (NodeType == VerseInc::EAstNodeType::Literal_Number)
	{
		return bOperand && !static_cast<const VerseInc::CExpressionBase&>(Node).HasAttributes();
	}
	if ((NodeType != VerseInc::EAstNodeType::Invoke_BinaryArithmetic && NodeType != VerseInc::EAstNodeType::Invoke_UnaryArithmetic
			&& !(bOperand && NodeType == VerseInc::EAstNodeType::Invoke_MakeTuple))
		|| static_cast<const VerseInc::CExpressionBase&>(Node).HasAttributes())
	{
		return false;
	}
	bool bArithmetic = true;
	Node.VisitChildrenLambda([&bArithmetic](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bArithmetic = bArithmetic && IsArithmeticOfNames(Child, true);
	});
	return bArithmetic;
}

// Whether Target is Node or under it, with only array, map and option formers between the two
static bool IsUnderTypeFormers(const VerseInc::CAstNode& Node, const VerseInc::CAstNode& Target)
{
	if (&Node == &Target)
	{
		return true;
	}
	const VerseInc::EAstNodeType NodeType = Node.GetNodeType();
	if (NodeType != VerseInc::EAstNodeType::Invoke_ArrayFormer && NodeType != VerseInc::EAstNodeType::Invoke_MapFormer && NodeType != VerseInc::EAstNodeType::Invoke_OptionFormer)
	{
		return false;
	}
	bool bUnder = false;
	Node.VisitChildrenLambda([&bUnder, &Target](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bUnder = bUnder || IsUnderTypeFormers(Child, Target);
	});
	return bUnder;
}

// What Node, the body of a function with no return type or a part of it, has of the function: as written
enum class ESelfType : uint8
{
	// A type variable of the function
	None,

	// A call of the function with its own type variables
	Call,

	// Such a call under array and option formers
	UnderFormer,

	NotHandled,
};

static ESelfType FindSelfType(const VerseInc::CExpressionBase& Node, const uLang::CUTF8StringView& FunctionName, const TArray<uLang::CUTF8StringView>& ParamNames)
{
	if (Node.HasAttributes())
	{
		return ESelfType::NotHandled;
	}
	const VerseInc::EAstNodeType NodeType = Node.GetNodeType();
	if (NodeType == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return IsPlainName(Node) && ParamNames.Contains(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText()) ? ESelfType::None : ESelfType::NotHandled;
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_ArrayFormer || NodeType == VerseInc::EAstNodeType::Invoke_OptionFormer)
	{
		const VerseInc::CExpressionBase* Inner = NodeType == VerseInc::EAstNodeType::Invoke_ArrayFormer
			? static_cast<const VerseInc::CExprArrayTypeFormer&>(Node).GetInnerTypeAst().Get() : static_cast<const VerseInc::CExprOptionTypeFormer&>(Node).GetInnerTypeAst().Get();
		const ESelfType InnerType = Inner != nullptr ? FindSelfType(*Inner, FunctionName, ParamNames) : ESelfType::NotHandled;
		return InnerType == ESelfType::Call ? ESelfType::UnderFormer : InnerType;
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_Invocation)
	{
		const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(Node);
		if (!Invocation.GetCallee() || !IsPlainName(*Invocation.GetCallee()) || !(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Invocation.GetCallee())._Symbol.GetText() == FunctionName)
			|| !Invocation.GetArgument() || Invocation.GetArgument()->HasAttributes())
		{
			return ESelfType::NotHandled;
		}
		TArray<const VerseInc::CExpressionBase*, TInlineAllocator<4>> Arguments;
		if (Invocation.GetArgument()->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
		{
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(*Invocation.GetArgument()).GetSubExprs())
			{
				Arguments.Add(SubExpr.Get());
			}
		}
		else
		{
			Arguments.Add(Invocation.GetArgument().Get());
		}
		if (Arguments.Num() != ParamNames.Num())
		{
			return ESelfType::NotHandled;
		}
		for (int32 Index = 0; Index < Arguments.Num(); ++Index)
		{
			if (!IsPlainName(*Arguments[Index]) || !(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Arguments[Index])._Symbol.GetText() == ParamNames[Index]))
			{
				return ESelfType::NotHandled;
			}
		}
		return ESelfType::Call;
	}
	return ESelfType::NotHandled;
}

// As RequireTypeIsNotRecursive finds the types of Function, written in a body with no return type, to be made of
// themselves in the task of its definition (LSA:10355-10366, 22441-22452), from what is written: each parameter is
// `t:type` with a name that means nothing else, the body is array and option formers around one call of the function
// with its own type variables, and the function is named nowhere else in the root.
static bool IsMadeOfItself(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const VerseInc::CExprInvocation& Invocation,
	const VerseInc::CExprIdentifierUnresolved& Identifier, const TQueryHandle<FDefinition>& Function)
{
	const uLang::CUTF8StringView FunctionName = Identifier._Symbol.GetText();
	if (DefinitionNode.ValueDomain() || !DefinitionNode.Value() || DefinitionNode.HasAttributes() || Invocation.HasAttributes() || !IsPlainName(Identifier) || !Invocation.GetArgument()
		|| Invocation.GetArgument()->HasAttributes())
	{
		return false;
	}

	TArray<const VerseInc::CExpressionBase*, TInlineAllocator<4>> Params;
	if (Invocation.GetArgument()->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(*Invocation.GetArgument()).GetSubExprs())
		{
			Params.Add(SubExpr.Get());
		}
	}
	else
	{
		Params.Add(Invocation.GetArgument().Get());
	}
	TArray<uLang::CUTF8StringView> ParamNames;
	for (const VerseInc::CExpressionBase* Param : Params)
	{
		const VerseInc::CExprDefinition* ParamDefinition = Param->GetNodeType() == VerseInc::EAstNodeType::Definition && !Param->HasAttributes() ? static_cast<const VerseInc::CExprDefinition*>(Param) : nullptr;
		if (ParamDefinition == nullptr || !ParamDefinition->Element() || !IsPlainName(*ParamDefinition->Element()) || ParamDefinition->IsNamed() || ParamDefinition->Value()
			|| !ParamDefinition->ValueDomain() || ParamDefinition->ValueDomain()->HasAttributes() || !IsTypeWord(Analysis.Context, *ParamDefinition->ValueDomain()))
		{
			return false;
		}
		const uLang::CUTF8StringView ParamName = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*ParamDefinition->Element())._Symbol.GetText();
		TArray<TQueryHandle<FDefinition>> Others;
		if (ParamName == FunctionName || ParamNames.Contains(ParamName)
			|| !ResolveDefinitionWithLocals(Analysis, Analysis.CurrentScope, uLang::CUTF8String(ParamName), FQualifier(), Others) || !Others.IsEmpty())
		{
			return false;
		}
		ParamNames.Add(ParamName);
	}
	if (ParamNames.IsEmpty() || FindSelfType(*DefinitionNode.Value(), FunctionName, ParamNames) != ESelfType::UnderFormer)
	{
		return false;
	}

	// The name means this function alone, and is written in its definee and in the one call
	const TArray<int32> Locals = Analysis.Tree.FindVisibleLocals(Analysis.CurrentScope, FunctionName);
	const VerseInc::CAstNode* Root = Function.Get()->Node.Member.IsNullOrEmpty() ? nullptr : Function.Get()->Node.Member.Get()->Ast.Root.Get();
	return Locals.Num() == 1 && Analysis.Tree.Locals[Locals[0]].Definition == Function && Root != nullptr && CountNames(*Root, FunctionName) == 2
		&& CountNames(DefinitionNode, FunctionName) == 2;
}

static void CollectParamDefaults(IQueryContext& Context, const VerseInc::CExpressionBase& Params, TFunctionRef<void(const VerseInc::CExpressionBase&)> Collect);

// The function of Node, if Node is a `type{..}` of a function definition. Null of any other node.
static const VerseInc::CExprDefinition* GetTypeMacroFunction(IQueryContext& Context, const VerseInc::CAstNode& Node)
{
	if (Node.GetNodeType() != VerseInc::EAstNodeType::MacroCall)
	{
		return nullptr;
	}
	const VerseInc::CExpressionBase* Value = GetTypeMacroValue(Context, static_cast<const VerseInc::CExprMacroCall&>(Node));
	if (Value == nullptr || Value->GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return nullptr;
	}
	const VerseInc::CExprDefinition& Function = static_cast<const VerseInc::CExprDefinition&>(*Value);
	const VerseInc::CExpressionBase* Element = Function.Element().Get();
	return Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation && static_cast<const VerseInc::CExprInvocation&>(*Element).GetArgument() ? &Function : nullptr;
}

// The number of functions of the `type{..}` macros at and under Node that have the name Name: each defines the name, which
// is no use of it there
static int32 CountTypeMacroFunctionsOfName(IQueryContext& Context, const VerseInc::CAstNode& Node, const uLang::CUTF8StringView& Name)
{
	int32 Count = 0;
	if (const VerseInc::CExprDefinition* Function = GetTypeMacroFunction(Context, Node))
	{
		const VerseInc::CExpressionBase* Callee = static_cast<const VerseInc::CExprInvocation&>(*Function->Element()).GetCallee().Get();
		Count += Callee != nullptr && Callee->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee)._Symbol.GetText() == Name ? 1 : 0;
	}
	Node.VisitChildrenLambda([&Count, &Context, &Name](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		Count += CountTypeMacroFunctionsOfName(Context, Child, Name);
	});
	return Count;
}

// Calls Collect with the default of each parameter of the function of a `type{..}` at or under Type, the type of a parameter
static void CollectTypeMacroDefaults(IQueryContext& Context, const VerseInc::CAstNode& Type, TFunctionRef<void(const VerseInc::CExpressionBase&)> Collect)
{
	if (const VerseInc::CExprDefinition* Function = GetTypeMacroFunction(Context, Type))
	{
		CollectParamDefaults(Context, *static_cast<const VerseInc::CExprInvocation&>(*Function->Element()).GetArgument(), Collect);
		return;
	}
	Type.VisitChildrenLambda([&Context, &Collect](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		CollectTypeMacroDefaults(Context, Child, Collect);
	});
}

// Calls Collect with the default of each parameter of Params, what is in the parentheses of a function definition, and of
// each parameter of the function of a `type{..}` in the type of one
static void CollectParamDefaults(IQueryContext& Context, const VerseInc::CExpressionBase& Params, TFunctionRef<void(const VerseInc::CExpressionBase&)> Collect)
{
	if (Params.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Params).GetSubExprs())
		{
			CollectParamDefaults(Context, *SubExpr, Collect);
		}
	}
	else if (Params.GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
	{
		if (static_cast<const VerseInc::CExprWhere&>(Params).Lhs())
		{
			CollectParamDefaults(Context, *static_cast<const VerseInc::CExprWhere&>(Params).Lhs(), Collect);
		}
	}
	else if (Params.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		const VerseInc::CExprDefinition& Param = static_cast<const VerseInc::CExprDefinition&>(Params);
		if (Param.ValueDomain())
		{
			CollectTypeMacroDefaults(Context, *Param.ValueDomain(), Collect);
		}
		if (Param.Value())
		{
			Collect(*Param.Value());
		}
	}
}

void CollectLocalFunction(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& Definition, const TQueryHandle<FDefinition>& Function, int32 Scope,
	TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild)
{
	// As CreateFunction (LSA:9859): the function is a definition of the scope it is written in, and a scope in it
	FAnalyzedExpression& Tree = Analysis.Tree;
	Tree.AddLocal(Function, Scope, GetPosition(Analysis, Definition));
	const int32 FunctionScope = Tree.AddFunctionScope(Scope, GetSourceId(Analysis, Definition), Function);

	// As the guards of the type task and of the body task (LSA:9990, 10308-10309): what is under the default of a
	// parameter (LSA:9568-9596) and under the body is of the function's scope
	TGuardValue<TQueryHandle<FScope>> ScopeGuard(Analysis.Scope, Analysis.Context.Execute(ScopeQuery, MakeFunctionScopeKey(Function)));
	TGuardValue<TQueryHandle<FDefinition>> FunctionGuard(Analysis.Function, Function);
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation && static_cast<const VerseInc::CExprInvocation&>(*Element).GetArgument())
	{
		CollectParamDefaults(Analysis.Context, *static_cast<const VerseInc::CExprInvocation&>(*Element).GetArgument(), [&CollectChild, FunctionScope](const VerseInc::CExpressionBase& Default)
		{
			CollectChild(Default, FunctionScope);
		});
	}
	if (Definition.Value())
	{
		CollectChild(*Definition.Value(), FunctionScope);
	}
}

bool IsLocalFunctionWithNoReturnType(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition)
{
	if (!IsLocal(*Definition.Get()) || Definition.Get()->Kind != EDeclarationKind::Function)
	{
		return false;
	}
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Definition.Get()->Node.Get());
	if (DefinitionNode.ValueDomain())
	{
		return false;
	}

	// The body of a macro that defines a type or a module has a signature that is made for the macro alone
	return !DefinitionNode.Value() || (DefinitionNode.Value()->GetNodeType() == VerseInc::EAstNodeType::MacroCall
		&& GetDefinitionMacro(Context, static_cast<const VerseInc::CExprMacroCall&>(*DefinitionNode.Value())) != EDefinitionMacro::None);
}

// Whether Definition is a function of the root that is written after Identifier, a use
static bool IsLocalFunctionAfterUse(const FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const TQueryHandle<FDefinition>& Definition)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	const int32 Local = IsLocal(*Definition.Get()) && Definition.Get()->Kind == EDeclarationKind::Function ? Tree.FindLocal(Definition) : -1;
	return Local != -1 && Tree.Locals[Local].Position >= (Identifier.Position != -1 ? Identifier.Position : GetPosition(Analysis, *Identifier.MappedNode));
}

// The use Identifier, which the lookup found a local written after it of, is answered: CheckLocals has nothing to decide of it
static void AnswerUseBeforeLocal(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier)
{
	const uint64 Source = GetSourceId(Analysis, *Identifier.MappedNode).Hash;
	Analysis.Tree.UsesBeforeLocal.RemoveAll([Source](const FUseBeforeLocal& Use) { return Use.Source.Hash == Source; });
}

bool IsUseBeforeLocalFunctions(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const TArray<TQueryHandle<FDefinition>>& Definitions)
{
	for (const TQueryHandle<FDefinition>& Definition : Definitions)
	{
		if (!IsLocalFunctionAfterUse(Analysis, Identifier, Definition))
		{
			return false;
		}
	}
	AnswerUseBeforeLocal(Analysis, Identifier);
	return true;
}

bool GetDefinitionsBeforeUse(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const TArray<TQueryHandle<FDefinition>>& Definitions,
	TArray<TQueryHandle<FDefinition>>& OutEarlier)
{
	OutEarlier = Definitions.FilterByPredicate([&Analysis, &Identifier](const TQueryHandle<FDefinition>& Definition) { return !IsLocalFunctionAfterUse(Analysis, Identifier, Definition); });
	if (OutEarlier.Num() == Definitions.Num())
	{
		return false;
	}
	AnswerUseBeforeLocal(Analysis, Identifier);
	return true;
}

bool CheckLocalFunction(FExpressionAnalysis& Analysis, int32 Local)
{
	const TQueryHandle<FDefinition> Function = Analysis.Tree.Locals[Local].Definition;
	const int32 FunctionScope = Analysis.Tree.FindFunctionScope(Function);
	check(FunctionScope != -1);
	if (Analysis.Tree.Nodes[Analysis.Tree.AnalyzedLocals[Local].Node].GetNodeType() == VerseInc::EAstNodeType::Error_)
	{
		// A function whose types are made of themselves: its parameters name nothing else (IsMadeOfItself)
		return true;
	}
	for (const FFunctionMember& Member : Analysis.Context.Execute(FunctionMembersQuery, Function).Get()->Members)
	{
		if (!RequireUnambiguousLocalFunctionParameter(Analysis, Member.Definition, FunctionScope))
		{
			return false;
		}
	}
	return true;
}

bool GetLocalFunctionScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Function, FEnclosingFunctionStates& OutStates,
	FTypeExpressionScope& OutScope)
{
	check(IsLocal(Function) && Function.Kind == EDeclarationKind::Function);

	// The functions the definition is in, the nearest first: each is the scope the one inside it is written in
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>> Functions;
	TQueryHandle<FScope> Scope = Function.Scope;
	while (Scope.Get()->Kind == EScopeKind::Function)
	{
		Functions.Add(Scope.Get()->Function);
		Scope = Scope.Get()->Parent;
	}

	// The outermost is a function of a module or a method, or there is none: the root is written in Scope
	FTypeExpressionScope MemberScope;
	if (!GetMemberScope(Context, Project, Scope, Function.Node, OutStates.ClassFunction, MemberScope))
	{
		return false;
	}

	FFunctionState* Enclosing = MemberScope.Function;
	for (int32 Index = Functions.Num() - 1; Index >= 0; --Index)
	{
		FFunctionState& State = *OutStates.Functions.Add_GetRef(MakeUnique<FFunctionState>());
		if (!MakeBodyFunctionState(Context, Project, Functions[Index], State))
		{
			// TODO: a function in the body of one whose signature is not handled
			return false;
		}
		State.Enclosing = Enclosing;
		Enclosing = &State;
	}

	OutScope = FTypeExpressionScope{Function.Scope, Function.Node, Enclosing};
	OutStates.BodyFunctions = GetEarlierBodyFunctions(Context, Project, Function);
	OutScope.BodyFunctions = &OutStates.BodyFunctions;
	return true;
}

namespace
{
// Whether Type has no definition of the source in it: what DetectInaccessibleTypeDependencies reports nothing of
// (LSA:1606-1637)
bool HasNoDefinition(const TQueryHandle<FType>& Type)
{
	const FType& TypeData = *Type.Get();
	switch (TypeData.Kind)
	{
	case ETypeKind::False:
	case ETypeKind::True:
	case ETypeKind::Void:
	case ETypeKind::Any:
	case ETypeKind::Comparable:
	case ETypeKind::Logic:
	case ETypeKind::Int:
	case ETypeKind::Rational:
	case ETypeKind::Float:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
		return true;
	case ETypeKind::Tuple:
		for (const TQueryHandle<FType>& Element : TypeData.As<FTupleType>()->Elements)
		{
			if (!HasNoDefinition(Element))
			{
				return false;
			}
		}
		return true;
	case ETypeKind::Alias:
		return !TypeData.As<FAliasType>()->Definition.BuiltIn.IsNullOrEmpty() && HasNoDefinition(TypeData.As<FAliasType>()->AliasedType);
	case ETypeKind::Unknown:
	case ETypeKind::Path:
	case ETypeKind::Range:
	case ETypeKind::TypeType:
	case ETypeKind::Class:
	case ETypeKind::Module:
	case ETypeKind::Enumeration:
	case ETypeKind::Array:
	case ETypeKind::Generator:
	case ETypeKind::Map:
	case ETypeKind::Pointer:
	case ETypeKind::Reference:
	case ETypeKind::Option:
	case ETypeKind::Function:
	case ETypeKind::Variable:
	case ETypeKind::Named:
	case ETypeKind::Persistable:
	case ETypeKind::Union:
	case ETypeKind::Object:
	case ETypeKind::Slot:
	default:
		return false;
	}
}

// As AnalyzeParamExpression leaves the parameters of a function definition (LSA:9255-9654): the nodes of what is in the
// parentheses, each with the type the signature gave it
struct FLocalFunctionParams
{
	FExpressionAnalysis& Analysis;
	const FFunctionSignature& Signature;

	// The scope the signature is analyzed in
	const FTypeExpressionScope& Scope;

	// The function, and its scope in the tree
	const TQueryHandle<FDefinition>& LocalFunction;
	int32 FunctionScope;

	// The parameters that have a node
	int32 NumParams = 0;

	// The names of the parameters that have no node yet
	TArray<uLang::CUTF8StringView> LaterNames;

	// The names of all the parameters
	TArray<uLang::CUTF8StringView> AllNames;

	// The defaults that are analyzed
	int32 NumDefaults = 0;

	// OutNode is the node of Param, a parameter with no name of a parameter that is a function: it has the type its value
	// domain denotes. False if not handled.
	bool AddFunctionParamParam(const VerseInc::CExpressionBase& Param, int32& OutNode)
	{
		if (Param.GetNodeType() != VerseInc::EAstNodeType::Definition || Param.HasAttributes())
		{
			return false;
		}
		const VerseInc::CExprDefinition& Inner = static_cast<const VerseInc::CExprDefinition&>(Param);
		const VerseInc::CExpressionBase* Name = Inner.Element().Get();
		if ((Name != nullptr && (Name->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Name->HasAttributes()
				|| static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Name).Context() || static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Name).Qualifier()))
			|| (Inner.IsNamed() && Name == nullptr) || !Inner.ValueDomain() || Inner.Value())
		{
			// TODO: a parameter that is a function whose own parameter has a default, of which the task is queued all
			// the same (LSA:9568-9596), or is no name
			return false;
		}
		FTypeExpression Domain;
		AnalyzeTypeExpression(Analysis.Context, Analysis.Project, Scope, *Inner.ValueDomain(), Domain);
		if (Domain.Kind != ETypeExpressionKind::IsType)
		{
			return false;
		}

		// The name of the parameter of a parameter defines nothing (LSA:9076): it has the type of its value domain
		FAnalyzedDefinition InnerNode;
		if (Name != nullptr)
		{
			InnerNode.Element = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_Unresolved, GetSourceId(Analysis, *Name), IsMapped(*Name), Domain.PositiveType);
		}
		OutNode = Analysis.Tree.AddDefinition(GetSourceId(Analysis, Inner), IsMapped(Inner), Domain.PositiveType, InnerNode);
		return true;
	}

	// OutNode is the node of Definition, a parameter that is a function, as `H(:int):int`, whose name is called in
	// Invocation: the definition, the invocation and the name have the type of the parameter, and the tuple of the
	// function's parameters the parameters' type of it. False if not handled.
	bool AddFunctionParam(const VerseInc::CExprDefinition& Definition, const VerseInc::CExprInvocation& Invocation, int32& OutNode)
	{
		FAnalyzedExpression& Tree = Analysis.Tree;
		const VerseInc::CExpressionBase* Callee = Invocation.GetCallee().Get();
		const VerseInc::CExpressionBase& Argument = *Invocation.GetArgument();
		if (Callee == nullptr || Callee->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Callee->HasAttributes()
			|| static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Context() || static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Qualifier())
		{
			// TODO: a parameter that is a function whose name has a qualifier (LSA:9300-9654)
			return false;
		}

		const VerseInc::SAstNodeId Source = GetSourceId(Analysis, Definition);
		const FFunctionParam* SignatureParam = Signature.Params.IsValidIndex(NumParams) ? &Signature.Params[NumParams] : nullptr;
		++NumParams;
		if (SignatureParam == nullptr || SignatureParam->Node.Member.Identity.IsZero() || SignatureParam->Node.Id.Hash != Source.Hash || !SignatureParam->ImplicitParam.IsNullOrEmpty())
		{
			return false;
		}

		FAnalyzedInvocation Function;
		Function.CallsiteBracketStyle = static_cast<uint8>(Invocation._CallsiteBracketStyle);
		Function.Callee = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_Unresolved, GetSourceId(Analysis, *Callee), IsMapped(*Callee), SignatureParam->PositiveType);
		if (Argument.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
		{
			const FFunctionType* FunctionType = GetNormalType(Analysis, SignatureParam->NegativeType).Get()->As<FFunctionType>();
			if (Argument.HasAttributes() || FunctionType == nullptr)
			{
				return false;
			}
			TArray<int32, TInlineAllocator<4>> Elements;
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Argument).GetSubExprs())
			{
				if (!AddFunctionParamParam(*SubExpr, Elements.AddDefaulted_GetRef()))
				{
					return false;
				}
			}
			Function.Argument = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, GetSourceId(Analysis, Argument), IsMapped(Argument), FunctionType->ParamsType, Elements);
		}
		else if (!AddFunctionParamParam(Argument, Function.Argument))
		{
			return false;
		}
		FAnalyzedDefinition ParamNode;
		ParamNode.Element = Tree.AddInvocation(VerseInc::EAstNodeType::Invoke_Invocation, GetSourceId(Analysis, Invocation), IsMapped(Invocation), SignatureParam->PositiveType, Function);
		OutNode = Tree.AddDefinition(Source, IsMapped(Definition), SignatureParam->PositiveType, ParamNode);
		return true;
	}

	// OutNode is the default of Param, whose definition is Definition, with the type of the parameter applied to it: as
	// the Deferred_NonFunctionExpressions task of the parameter (LSA:9568-9596), which runs where the parameter is
	// analyzed. False if not handled.
	bool AddDefault(const VerseInc::CExprDefinition& Definition, const FFunctionParam& Param, int32& OutNode)
	{
		IQueryContext& Context = Analysis.Context;
		if (!Param.ImplicitParam.IsNullOrEmpty())
		{
			// TODO: the default of an explicit type parameter
			return false;
		}
		const TArray<uLang::CUTF8StringView> FunctionName{LocalFunction.Get()->Name.ToStringView()};
		if (NamesAnyOf(*Definition.Value(), FunctionName))
		{
			// TODO: a default that names its own function, whose signature is not made yet where the default is analyzed:
			// ErrSemantic_Unimplemented, "The signature of function `F` depends on itself." (Instantiate, LSA:23818-23826)
			return false;
		}

		// As ExplicitParam.DataDefinition: the parameter's definition in the function's scope
		TQueryHandle<FDefinition> ParamDefinition;
		for (const FFunctionMember& Member : Context.Execute(FunctionMembersQuery, LocalFunction).Get()->Members)
		{
			if (Member.Node.Hash == Param.Node.Id.Hash)
			{
				ParamDefinition = Member.Definition;
			}
		}
		FFunctionState FunctionState;
		if (ParamDefinition.IsNullOrEmpty() || !MakeBodyFunctionState(Context, Analysis.Project, LocalFunction, FunctionState))
		{
			return false;
		}
		FunctionState.Enclosing = Analysis.FunctionState;

		// _Context._Function is the function, and _Context._Scope is it too, whose definitions its parameters are
		// (LSA:9990, 10015)
		TGuardValue<TQueryHandle<FDefinition>> FunctionGuard(Analysis.Function, LocalFunction);
		TGuardValue<TQueryHandle<FScope>> ScopeGuard(Analysis.Scope, Context.Execute(ScopeQuery, MakeFunctionScopeKey(LocalFunction)));
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, FunctionScope);
		TGuardValue<FFunctionState*> FunctionStateGuard(Analysis.FunctionState, &FunctionState);

		// The function has no signature yet where the task runs: the effects are those a default has at least
		const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
		const FExprCtx ExprCtx = MakeDefaultExprCtx(Context).With(FAllowedEffects(EffectSets.Computes)).WithResultIsUsed(Param.NegativeType);

		// A default is analyzed as that of any body is (LSA:9569)
		TGuardValue<bool> FormsNotImplementedGuard(Analysis.bFormsNotImplemented, false);
		Analysis.DataMembers.Push(ParamDefinition);
		const bool bAnalyzed = AnalyzeExpression(Analysis, *Definition.Value(), ExprCtx, OutNode)
			&& ApplyTypeToExpression(Analysis, Param.NegativeType, Param.PositiveType, OutNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
				"This parameter expects to have a default of", "this default value", OutNode);
		Analysis.DataMembers.Pop();
		return bAnalyzed;
	}

	// As AddDefault, of the default of ParamAst, a parameter of Function, the function of a `type{..}` in the type of a
	// parameter, which has no definition and no node: the task runs where the function of the `type` is analyzed, in the
	// scope of that function (LSA:8170-8182, 9563-9597). False if not handled.
	bool AnalyzeTypeMacroDefault(const VerseInc::CExprDefinition& Function, const VerseInc::CExprDefinition& ParamAst, const FFunctionParam& Param)
	{
		IQueryContext& Context = Analysis.Context;
		FFunctionState FunctionState;
		if (!MakeBodyFunctionState(Context, Analysis.Project, LocalFunction, FunctionState))
		{
			return false;
		}
		FunctionState.Enclosing = Analysis.FunctionState;

		TGuardValue<TQueryHandle<FDefinition>> FunctionGuard(Analysis.Function, LocalFunction);
		TGuardValue<TQueryHandle<FScope>> ScopeGuard(Analysis.Scope,
			GetFunctionScope(Context, MakeAstNodeRef(Scope.Root, Function), TQueryHandle<FScope>(Context.Execute(ScopeQuery, MakeFunctionScopeKey(LocalFunction)))));
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, FunctionScope);
		TGuardValue<FFunctionState*> FunctionStateGuard(Analysis.FunctionState, &FunctionState);

		// The function of the `type` has no signature yet where the task runs: the effects are those a default has at least
		const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
		const FExprCtx ExprCtx = MakeDefaultExprCtx(Context).With(FAllowedEffects(EffectSets.Computes)).WithResultIsUsed(Param.NegativeType);
		TGuardValue<bool> FormsNotImplementedGuard(Analysis.bFormsNotImplemented, false);
		int32 ValueNode = -1;
		return AnalyzeExpression(Analysis, *ParamAst.Value(), ExprCtx, ValueNode)
			&& ApplyTypeToExpression(Analysis, Param.NegativeType, Param.PositiveType, ValueNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
				"This parameter expects to have a default of", "this default value", ValueNode);
	}

	// The defaults of the parameters of the function of each `type{..}` at and under Type, the type of a parameter, are
	// analyzed: OutNumAnalyzed counts them. False if one is not handled.
	bool AnalyzeTypeMacroDefaults(const VerseInc::CAstNode& Type, int32& OutNumAnalyzed)
	{
		IQueryContext& Context = Analysis.Context;
		const VerseInc::CExprDefinition* Function = GetTypeMacroFunction(Context, Type);
		if (Function == nullptr)
		{
			bool bHandled = true;
			Type.VisitChildrenLambda([this, &OutNumAnalyzed, &bHandled](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
			{
				bHandled = bHandled && AnalyzeTypeMacroDefaults(Child, OutNumAnalyzed);
			});
			return bHandled;
		}
		if (CountParameterDefaults(Context, *Function->Element()) + (Function->ValueDomain() ? CountParameterDefaults(Context, *Function->ValueDomain()) : 0) == 0)
		{
			return true;
		}
		if (!IsFunctionTypeDefinition(Context, Scope, *Function))
		{
			return false;
		}

		// The types of the parameters: what the signature reports and checks, the signature of the function has
		FTypeExpressionScope SilentScope = Scope;
		SilentScope.Glitches = nullptr;
		SilentScope.UseChecks = nullptr;
		SilentScope.Values = nullptr;
		FFunctionSignature TypeSignature;
		AnalyzeFunctionSignature(Context, Analysis.Project, SilentScope, *Function, TQueryHandle<FDefinition>(), TypeSignature);
		if (TypeSignature.Kind != EFunctionSignatureKind::HasSignature)
		{
			return false;
		}

		TArray<uLang::CUTF8StringView> TypeParamNames;
		AddParamDefinitionNames(*static_cast<const VerseInc::CExprInvocation&>(*Function->Element()).GetArgument(), TypeParamNames);
		for (const FFunctionParam& Param : TypeSignature.Params)
		{
			const VerseInc::CExpressionBase* ParamNode = Param.Node.Member.IsNullOrEmpty() ? nullptr : Param.Node.Get();
			if (ParamNode == nullptr || ParamNode->GetNodeType() != VerseInc::EAstNodeType::Definition || !static_cast<const VerseInc::CExprDefinition&>(*ParamNode).Value())
			{
				continue;
			}
			const VerseInc::CExprDefinition& ParamAst = static_cast<const VerseInc::CExprDefinition&>(*ParamNode);
			if (!Param.ImplicitParam.IsNullOrEmpty() || NamesAnyOf(*ParamAst.Value(), TypeParamNames) || NamesAnyOf(*ParamAst.Value(), AllNames))
			{
				// TODO: the default of an explicit type parameter, and a default that names a parameter of the function of the
				// `type` or of the function it is written in, which is data the tree has no local of
				return false;
			}
			if (!AnalyzeTypeMacroDefault(*Function, ParamAst, Param))
			{
				return false;
			}
			++OutNumAnalyzed;
		}

		// TODO: the default of a parameter of a parameter that is a function, and of the function of a `type` in the type
		// of a parameter or in the return type of this one: the caller counts them
		return true;
	}

	// OutNode is the node of Param, whose place among the parameters has the type PositionType. False if not handled.
	bool AddParam(const VerseInc::CExpressionBase& Param, const TQueryHandle<FType>& PositionType, int32& OutNode)
	{
		FAnalyzedExpression& Tree = Analysis.Tree;
		if (Param.GetNodeType() == VerseInc::EAstNodeType::Definition_Where && !Param.HasAttributes())
		{
			return AddWhere(static_cast<const VerseInc::CExprWhere&>(Param), PositionType, OutNode);
		}
		if (Param.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple && !Param.HasAttributes())
		{
			return AddTuple(static_cast<const VerseInc::CExprMakeTuple&>(Param), PositionType, OutNode);
		}
		if (Param.GetNodeType() != VerseInc::EAstNodeType::Definition || Param.HasAttributes())
		{
			// TODO: a tuple among the parameters and a parameter that is no definition (LSA:9300-9654)
			return false;
		}

		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Param);
		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		if ((Definition.ValueDomain() && NamesAnyOf(*Definition.ValueDomain(), LaterNames))
			|| (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation && NamesAnyOf(*Element, LaterNames)))
		{
			// TODO: a type that names its own parameter or one after it, which is the data the parameter is there
			// (ErrSemantic_Unimplemented, "Can't access a data definition's value from a preceding expression.")
			return false;
		}
		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation && !Definition.IsNamed() && Definition.ValueDomain() && !Definition.Value())
		{
			// The attributes of the invocation are the effects of the parameter's type, which the signature has
			return AddFunctionParam(Definition, static_cast<const VerseInc::CExprInvocation&>(*Element), OutNode);
		}
		if ((Element != nullptr && (Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Element->HasAttributes())) || !Definition.ValueDomain()
			|| (Element == nullptr && (Definition.IsNamed() || Definition.Value())))
		{
			// TODO: a parameter with attributes, and one that is no name and no function
			return false;
		}
		if (Element != nullptr)
		{
			const VerseInc::CExprIdentifierUnresolved& Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element);
			if (Name.Context() || Name.Qualifier())
			{
				// TODO: a parameter whose name has a qualifier (LSA:9196-9204)
				return false;
			}
		}

		// The data definitions are made in the order the parameters are written (LSA:9196-9211): one with no name has no node
		const VerseInc::SAstNodeId Source = GetSourceId(Analysis, Definition);
		const FFunctionParam* SignatureParam = Signature.Params.IsValidIndex(NumParams) ? &Signature.Params[NumParams] : nullptr;
		++NumParams;
		if (SignatureParam == nullptr || SignatureParam->Node.Member.Identity.IsZero() != (Element == nullptr) || (Element != nullptr && SignatureParam->Node.Id.Hash != Source.Hash)
			|| SignatureParam->bNamed != Definition.IsNamed())
		{
			return false;
		}

		// The element has the type the value domain denotes (LSA:9464-9466), which of an explicit type parameter, `t:type`,
		// is not the type the parameter has in the end (LSA:9469-9546)
		TQueryHandle<FType> ElementType = SignatureParam->PositiveType;
		if (!SignatureParam->ImplicitParam.IsNullOrEmpty())
		{
			if (Element == nullptr || Definition.ValueDomain()->HasAttributes())
			{
				// TODO: an explicit type parameter with no name, and one with attributes on its bound
				return false;
			}
			if (IsTypeWord(Analysis.Context, *Definition.ValueDomain()) || Definition.ValueDomain()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				// A bound that is a name is an alias, as `type` is, which the bound of the type variable is not
				FTypeExpression Domain;
				AnalyzeTypeExpression(Analysis.Context, Analysis.Project, Scope, *Definition.ValueDomain(), Domain);
				if (Domain.Kind != ETypeExpressionKind::IsType)
				{
					return false;
				}
				ElementType = Domain.PositiveType;
			}
			else
			{
				// What the bound denotes is the positive bound of the type variable (LSA:9505-9508)
				ElementType = SignatureParam->ImplicitParam.Get()->PositiveType;
			}
		}

		// The function of a `type{..}` in the type is analyzed where the type is (LSA:9419-9431), and its defaults with it
		const int32 NumTypeDefaults = CountParameterDefaults(Analysis.Context, *Definition.ValueDomain());
		int32 NumTypeDefaultsAnalyzed = 0;
		if (NumTypeDefaults > 0 && (!AnalyzeTypeMacroDefaults(*Definition.ValueDomain(), NumTypeDefaultsAnalyzed) || NumTypeDefaultsAnalyzed != NumTypeDefaults))
		{
			return false;
		}

		// The definition has the type of the parameter (LSA:9561).
		// TODO: the value domain is no child (FAnalyzedDefinition): the analyzed type comes with types as expressions
		FAnalyzedDefinition ParamNode;
		if (Element != nullptr)
		{
			LaterNames.RemoveSingle(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element)._Symbol.GetText());
			ParamNode.Element = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_Unresolved, GetSourceId(Analysis, *Element), IsMapped(*Element), ElementType);
		}
		if (Definition.Value() && !AddDefault(Definition, *SignatureParam, ParamNode.Value))
		{
			return false;
		}
		NumDefaults += NumTypeDefaultsAnalyzed + (Definition.Value() ? 1 : 0);
		OutNode = Tree.AddDefinition(Source, IsMapped(Definition), SignatureParam->PositiveType, ParamNode);
		return true;
	}

	// OutNode is the node of Where, a parameter with the type variables that are written after it (LSA:9300-9343): it has
	// the type of the parameter, and each type variable the type its value domain denotes. False if not handled.
	bool AddWhere(const VerseInc::CExprWhere& Where, const TQueryHandle<FType>& PositionType, int32& OutNode)
	{
		FAnalyzedExpression& Tree = Analysis.Tree;
		TArray<int32, TInlineAllocator<4>> Children;
		if (!Where.Lhs() || Where.Lhs()->GetNodeType() == VerseInc::EAstNodeType::Definition_Where || !AddParam(*Where.Lhs(), PositionType, Children.AddDefaulted_GetRef()))
		{
			// TODO: a `where` of another `where`
			return false;
		}
		for (const uLang::TSPtr<VerseInc::CExpressionBase>& Rhs : Where.Rhs())
		{
			if (Rhs && Rhs->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				// What is no definition is no type variable, as `0 <= Index`: nothing analyzes it (LSA:9012-9030)
				continue;
			}
			const VerseInc::CExprDefinition* Variable = Rhs && Rhs->GetNodeType() == VerseInc::EAstNodeType::Definition && !Rhs->HasAttributes()
				? static_cast<const VerseInc::CExprDefinition*>(Rhs.Get()) : nullptr;
			const VerseInc::CExpressionBase* Name = Variable != nullptr ? Variable->Element().Get() : nullptr;
			if (Name == nullptr || Name->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Name->HasAttributes()
				|| static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Name).Context() || static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Name).Qualifier()
				|| Variable->IsNamed() || !Variable->ValueDomain() || Variable->Value())
			{
				// TODO: a type variable that is written another way than `t:bound` (LSA:8924-8975)
				return false;
			}
			FTypeExpression Domain;
			AnalyzeTypeExpression(Analysis.Context, Analysis.Project, Scope, *Variable->ValueDomain(), Domain);
			if (Domain.Kind != ETypeExpressionKind::IsType)
			{
				// TODO: a bound that names a type variable of the same `where`
				return false;
			}
			FAnalyzedDefinition VariableNode;
			VariableNode.Element = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_Unresolved, GetSourceId(Analysis, *Name), IsMapped(*Name), Domain.PositiveType);
			Children.Add(Tree.AddDefinition(GetSourceId(Analysis, *Variable), IsMapped(*Variable), Domain.PositiveType, VariableNode));
		}
		const TQueryHandle<FType> ParamType = Tree.Nodes[Children[0]].ResultType;
		OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Definition_Where, GetSourceId(Analysis, Where), IsMapped(Where), ParamType, Children);
		return true;
	}

	// OutNode is the node of Tuple, parameters in parentheses, which has the type TupleType (LSA:9388-9391). False if not handled.
	bool AddTuple(const VerseInc::CExprMakeTuple& Tuple, const TQueryHandle<FType>& TupleType, int32& OutNode)
	{
		// The type of the place of each parameter: a tuple of one type for each
		const FTupleType* Type = TupleType.IsNullOrEmpty() ? nullptr : GetNormalType(Analysis, TupleType).Get()->As<FTupleType>();
		const bool bElementTypes = Type != nullptr && Type->Elements.Num() == Tuple.GetSubExprs().Num();
		TArray<int32, TInlineAllocator<4>> Elements;
		for (int32 Index = 0; Index < Tuple.GetSubExprs().Num(); ++Index)
		{
			if (!AddParam(*Tuple.GetSubExprs()[Index], bElementTypes ? Type->Elements[Index] : TQueryHandle<FType>(), Elements.AddDefaulted_GetRef()))
			{
				return false;
			}
		}
		if (TupleType.IsNullOrEmpty())
		{
			return false;
		}
		OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, GetSourceId(Analysis, Tuple), IsMapped(Tuple), TupleType, Elements);
		return true;
	}

	// OutNode is the node of Params, the argument of the invocation a function definition has on its left: it has the
	// type of the parameters, which the function's type takes. False if not handled.
	bool AddParams(const VerseInc::CExpressionBase& Params, int32& OutNode)
	{
		AddParamDefinitionNames(Params, LaterNames);
		AllNames = LaterNames;
		return AddParam(Params, Signature.NegativeType.Get()->ParamsType, OutNode);
	}
};
} // namespace

bool AnalyzeMacroCall_Type(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
	if (Clause.Exprs().Num() != 1)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro, "`type` clause must contain a single expression.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	if (IsModuleUsingOperand(Analysis))
	{
		// The operand of a `using` of a module must name a module
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedModule);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Analyze the abstract value subexpression, in a new scope that is the current scope
	const VerseInc::CExpressionBase& AbstractValue = *Clause.Exprs()[0];
	int32 TypeScope = -1;
	if (!EnterControlScope(Analysis, GetSourceId(Analysis, MacroCall), TypeScope) || !Tree.Scopes[TypeScope].bType)
	{
		return false;
	}
	TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, TypeScope);
	FExprCtx ExprCtx = MakeDefaultExprCtx(Context).With(FAllowedEffects(Context.Execute(BuiltInTableQuery).Get()->EffectSets.Computes | Context.Execute(BuiltInTableQuery).Get()->EffectSets.Dictates));
	ExprCtx.bAllowReservedUnderscoreFunctionIdentifier = true;

	// Require that the abstract value subexpression is in the form of a function definition. A definition directly in an
	// attribute expression, which one in `type{..}` is, is an error (LSA:21282-21292)
	const bool bInAttribute = IsDirectlyInAttribute(Analysis);
	TQueryHandle<FDefinition> Definition;
	if (AbstractValue.GetNodeType() == VerseInc::EAstNodeType::Definition && !bInAttribute)
	{
		if (!IsDefinitionLhsDefineable(static_cast<const VerseInc::CExprDefinition&>(AbstractValue)))
		{
			// TODO: a definition in `type{..}` whose left side cannot be defined
			return false;
		}
		Definition = Context.Execute(DefinitionQuery, MakeAstNodeRef(Analysis.Owner, AbstractValue), TLazyQueryHandle<FScope>(Analysis.Scope), EDefinitionSite::Local);
	}
	if (Definition.IsNullOrEmpty() || Definition.Get()->Kind != EDeclarationKind::Function)
	{
		// What is no function definition, a definition of data too, which is analyzed in the scope of the `type{..}`
		// (LSA:8217-8228)
		int32 ValueNode = -1;
		if (!AnalyzeExpression(Analysis, AbstractValue, ExprCtx, ValueNode))
		{
			return false;
		}
		if (Tree.Nodes[ValueNode].GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
		{
			// The type of types of the type the `where` is of (LSA:8210-8216)
			const TQueryHandle<FType> WhereType = Tree.Nodes[ValueNode].ResultType;
			const TQueryHandle<FType> TypeType = Context.Execute(TypeTypeQuery, WhereType, WhereType, Verse::ETypeConstraintFlags::None);
			OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Literal_Type, GetSourceId(Analysis, MacroCall), IsMapped(MacroCall), TypeType, MakeArrayView(&ValueNode, 1));
			return true;
		}
		if (!IsUnknownType(Analysis, Tree.Nodes[ValueNode].ResultType))
		{
			ReportGlitch(Analysis.Glitches, AbstractValue, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "type does not yet support subexpressions other than function declarations and 'where' clauses.");
		}
		OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, GetSourceId(Analysis, MacroCall), true, TQueryHandle<FType>(), MakeArrayView(&ValueNode, 1));
		return true;
	}
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(AbstractValue);
	int32 FunctionNode = -1;
	if (!AnalyzeLocalFunctionDefinition(Analysis, DefinitionNode, Definition, ExprCtx, FunctionNode))
	{
		return false;
	}

	// Don't allow function definitions with a body
	if (DefinitionNode.Value())
	{
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "`type` does not yet support function definitions with a body");
	}

	// The type of types of the function's type
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Analysis.Project, Definition).Get();
	const TQueryHandle<FType> TypeType = Context.Execute(TypeTypeQuery, TQueryHandle<FType>(Signature.NegativeType), TQueryHandle<FType>(Signature.PositiveType), Verse::ETypeConstraintFlags::None);
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Literal_Type, GetSourceId(Analysis, MacroCall), IsMapped(MacroCall), TypeType, MakeArrayView(&FunctionNode, 1));
	return true;
}

// The identifiers under Node, each with what its qualifier and context have, that name a local the analysis sees or what
// a `using` of the body has (NamesVisibleLocal)
static void CollectVisibleLocalNames(FExpressionAnalysis& Analysis, const VerseInc::CAstNode& Node, TArray<const VerseInc::CExprIdentifierUnresolved*>& OutIdentifiers)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node);
		const uLang::CUTF8StringView Name = Identifier._Symbol.GetText();
		if (!Analysis.Tree.FindVisibleLocals(Analysis.CurrentScope, Name).IsEmpty() || MayNameUsingInstanceMember(Analysis, Analysis.CurrentScope, uLang::CUTF8String(Name)))
		{
			OutIdentifiers.Add(&Identifier);
		}
	}
	Node.VisitChildrenLambda([&Analysis, &OutIdentifiers](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		CollectVisibleLocalNames(Analysis, Child, OutIdentifiers);
	});
}

// As CollectVisibleLocalNames, but for the identifiers of Name
static void CollectVisibleLocalNamesBut(FExpressionAnalysis& Analysis, const VerseInc::CAstNode& Node, const uLang::CUTF8StringView& Name,
	TArray<const VerseInc::CExprIdentifierUnresolved*>& OutIdentifiers)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		if (!(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText() == Name))
		{
			CollectVisibleLocalNames(Analysis, Node, OutIdentifiers);
		}
		return;
	}
	Node.VisitChildrenLambda([&Analysis, &Name, &OutIdentifiers](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		CollectVisibleLocalNamesBut(Analysis, Child, Name, OutIdentifiers);
	});
}

static void CollectVisibleLocalNamesOfParams(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Params, const uLang::CUTF8StringView& FunctionName,
	TArray<const VerseInc::CExprIdentifierUnresolved*>& OutIdentifiers);

// As CollectVisibleLocalNamesBut, of the type of a parameter or the return type: the parameters of the function of a
// `type{..}` in it are as those of the function are
static void CollectVisibleLocalNamesOfParamType(FExpressionAnalysis& Analysis, const VerseInc::CAstNode& Node, const uLang::CUTF8StringView& Name,
	TArray<const VerseInc::CExprIdentifierUnresolved*>& OutIdentifiers)
{
	if (const VerseInc::CExprDefinition* Function = GetTypeMacroFunction(Analysis.Context, Node); Function != nullptr && Function->ValueDomain() && !Function->Value())
	{
		CollectVisibleLocalNamesOfParams(Analysis, *static_cast<const VerseInc::CExprInvocation&>(*Function->Element()).GetArgument(), Name, OutIdentifiers);
		CollectVisibleLocalNamesOfParamType(Analysis, *Function->ValueDomain(), Name, OutIdentifiers);
		return;
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		CollectVisibleLocalNamesBut(Analysis, Node, Name, OutIdentifiers);
		return;
	}
	Node.VisitChildrenLambda([&Analysis, &Name, &OutIdentifiers](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		CollectVisibleLocalNamesOfParamType(Analysis, Child, Name, OutIdentifiers);
	});
}

// Those of Params, what is in the parentheses of a function definition, anywhere but as the name of a parameter, which is
// no use, and in the default of one, which is analyzed with the state of the body
static void CollectVisibleLocalNamesOfParams(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Params, const uLang::CUTF8StringView& FunctionName,
	TArray<const VerseInc::CExprIdentifierUnresolved*>& OutIdentifiers)
{
	if (Params.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple && !Params.HasAttributes())
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Params).GetSubExprs())
		{
			CollectVisibleLocalNamesOfParams(Analysis, *SubExpr, FunctionName, OutIdentifiers);
		}
		return;
	}
	if (Params.GetNodeType() == VerseInc::EAstNodeType::Definition && !Params.HasAttributes())
	{
		const VerseInc::CExprDefinition& Param = static_cast<const VerseInc::CExprDefinition&>(Params);
		const VerseInc::CExpressionBase* Element = Param.Element().Get();
		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && !Element->HasAttributes()
			&& !static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element).Context() && !static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element).Qualifier())
		{
			if (Param.ValueDomain())
			{
				CollectVisibleLocalNamesOfParamType(Analysis, *Param.ValueDomain(), FunctionName, OutIdentifiers);
			}
			return;
		}
	}
	CollectVisibleLocalNamesBut(Analysis, Params, FunctionName, OutIdentifiers);
}

// Whether the signature of Local, a function written in the body, finds what Identifiers mean, names in it that the
// analysis sees a local of: its own analysis has no state of the body, and knows the functions of the body written before
// the function. A name of those alone is found: OutUses has each. A name of functions written after it alone is unknown
// to the signature, as to the legacy analyzer, which has not made them yet.
static bool SignatureFindsLocals(FExpressionAnalysis& Analysis, int32 Local, const TArray<const VerseInc::CExprIdentifierUnresolved*>& Identifiers,
	TArray<const VerseInc::CExprIdentifierUnresolved*>& OutUses)
{
	if (Identifiers.IsEmpty())
	{
		return true;
	}
	const FAnalyzedExpression& Tree = Analysis.Tree;
	const int32 Position = Tree.Locals[Local].Position;
	const TArray<TQueryHandle<FDefinition>> Earlier = GetEarlierBodyFunctions(Analysis.Context, Analysis.Project, *Tree.Locals[Local].Definition.Get());
	for (const VerseInc::CExprIdentifierUnresolved* Identifier : Identifiers)
	{
		const uLang::CUTF8StringView Name = Identifier->_Symbol.GetText();
		if (MayNameUsingInstanceMember(Analysis, Analysis.CurrentScope, uLang::CUTF8String(Name)))
		{
			// TODO: what a `using` of the body has
			return false;
		}
		int32 NumEarlier = 0;
		for (int32 Row : Tree.FindVisibleLocals(Analysis.CurrentScope, Name))
		{
			const FCollectedLocal& Other = Tree.Locals[Row];
			if (Other.Definition.Get()->Kind != EDeclarationKind::Function || Other.Position == Position || (Other.Position < Position && !Earlier.Contains(Other.Definition)))
			{
				// TODO: data of the body, whose type is state of the body; the function itself; and a function the
				// signature does not know
				return false;
			}
			NumEarlier += Other.Position < Position ? 1 : 0;
		}
		if (NumEarlier != Algo::CountIf(Earlier, [&Name](const TQueryHandle<FDefinition>& Function) { return Function.Get()->Name.ToStringView() == Name; }))
		{
			return false;
		}
		if (NumEarlier > 0)
		{
			OutUses.Add(Identifier);
		}
	}
	return true;
}

bool AnalyzeLocalFunctionDefinition(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const TQueryHandle<FDefinition>& Definition, const FExprCtx& InExprCtx,
	int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const FDefinition& Declaration = *Definition.Get();

	const VerseInc::CExpressionBase* Element = DefinitionNode.Element().Get();
	const VerseInc::CExprIdentifierUnresolved* Identifier = GetDefinedName(DefinitionNode);
	if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation || Identifier == nullptr || Declaration.bVar || Declaration.bLive)
	{
		// TODO: `var F()`, ErrSemantic_Unimplemented, "Function mutable variables with `var F()` syntax are not yet
		// implemented." (LSA:9794-9800), and a live function
		return false;
	}
	const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(*Element);
	if (Identifier->Context() || (Identifier->Qualifier() && !IsLocalQualifier(Context, Analysis.Scope, *Identifier->Qualifier())))
	{
		// TODO: an extension method, `(Lhs).Name(Rhs)`, and a name with a qualifier that is not `(local:)`, with what
		// VerifyQualificationIsOk reports of it (AnalyzeDefinitionQualifier, LSA:9996-9999, 21031-21041). `(local:)` is the
		// function, which is the function the qualifier is analyzed in: nothing is reported of it.
		return false;
	}

	if (!InExprCtx.bAllowReservedUnderscoreFunctionIdentifier || !(Identifier->_Symbol.GetText() == uLang::CUTF8StringView("_")))
	{
		RequireNonReservedSymbol(Context, *Identifier, Analysis.Scope.Get()->Package.Get()->EffectiveVerseVersion, Analysis.UploadedAtFNVersion, Analysis.Glitches);
	}

	// If this ExprCtx is passed along further, it is without the underscore allowance flag set
	FExprCtx ExprCtx = InExprCtx;
	ExprCtx.bAllowReservedUnderscoreFunctionIdentifier = false;

	// As the attributes of the name and of the definition (LSA:10141-10166)
	bool bPublic = false;
	bool bAccessLevel = false;
	if (!AnalyzeLocalFunctionAttributes(Analysis, DefinitionNode, *Identifier, bPublic, bAccessLevel))
	{
		return false;
	}
	const VerseInc::CExprMacroCall* DefinitionMacroCall = nullptr;
	const bool bMadeOfItself = IsMadeOfItself(Analysis, DefinitionNode, Invocation, *Identifier, Definition);
	if (!DefinitionNode.ValueDomain() && !bMadeOfItself)
	{
		if (DefinitionNode.Value() && DefinitionNode.Value()->GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(*DefinitionNode.Value());
			switch (GetDefinitionMacro(Context, MacroCall))
			{
			case EDefinitionMacro::Class:
			case EDefinitionMacro::Struct:
			case EDefinitionMacro::Interface:
			case EDefinitionMacro::Enum:
			case EDefinitionMacro::Union:
			case EDefinitionMacro::Module:
				DefinitionMacroCall = &MacroCall;
				break;
			case EDefinitionMacro::None:
			default:
				break;
			}
		}
		if (Identifier->HasAttributes() || DefinitionNode.HasAttributes() || (DefinitionMacroCall == nullptr && !DefinitionNode.Value()))
		{
			// TODO: an attribute on a function with no return type; and one with no body
			return false;
		}
	}

	// The names in the signature that the analysis sees a local of. The signature reads the body of a function with no
	// return type as a type expression.
	TArray<const VerseInc::CExprIdentifierUnresolved*> SignatureLocalNames;
	if (!DefinitionNode.ValueDomain() && !bMadeOfItself && DefinitionMacroCall == nullptr)
	{
		CollectVisibleLocalNames(Analysis, *DefinitionNode.Value(), SignatureLocalNames);
	}
	const bool bNoReturnType = !DefinitionNode.ValueDomain() && DefinitionMacroCall == nullptr;

	// As CreateFunction (LSA:9859): the local the collection made of the definition, in the scope the analysis is in
	const int32 Local = Tree.FindLocal(Definition);
	int32 FunctionScope = -1;
	if (Local == -1 || Tree.Locals[Local].Scope != Analysis.CurrentScope || Tree.AnalyzedLocals[Local].Node != -1
		|| !EnterControlScope(Analysis, GetSourceId(Analysis, DefinitionNode), FunctionScope) || !(Tree.Scopes[FunctionScope].Function == Definition))
	{
		// TODO: a definition the collection made no local of, or one of another scope: one the analysis comes to another way
		// than CollectLocals walks
		return false;
	}

	if (Identifier->Qualifier())
	{
		// As the Local case of VerifyQualificationIsOk (LSA:21186-21196)
		RequireLocalQualifierInFunction(Analysis, *Identifier->Qualifier(), Local);
	}

	if (!CanAccessEpicInternal(Context, Analysis.Scope) && IsControlScope(Analysis))
	{
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Functions declared at this scope are not supported.");
	}

	// As the Deferred_Attributes task, of a function with no implementation: the scope it is written in is no class and
	// no `type{..}` (LSA:10232-10237)
	if (!DefinitionNode.Value() && IsControlScope(Analysis))
	{
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedAbstractFunction);
	}

	// As ValidateLocalAccessLevelAttributes (LSA:21620-21638): disallow access level attributes on function local
	// definitions, those of a control scope. The scope of a function is none.
	if (bAccessLevel && IsInControlScopeKind(Analysis))
	{
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_AccessSpecifierNotAllowedOnLocal,
			uLang::CUTF8String("Function-local definition '%s' is not allowed to use access level attributes (e.g. <public>, <internal>)", Declaration.Name.AsCString()));
	}

	if (bMadeOfItself)
	{
		// The types of the function hold themselves: nothing else is reported of it, and nothing uses it
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Recursive types are not yet implemented.");
		OutNode = AddError(Analysis, DefinitionNode);
		Tree.AnalyzedLocals[Tree.FindLocal(Definition)].Node = OutNode;
		return true;
	}

	// The function's own name in its parameters or its return type: the function is found there, and has no signature yet
	// (Instantiate, LSA:23818-23826)
	const uLang::CUTF8StringView FunctionName = Identifier->_Symbol.GetText();
	const int32 NumOwnNames = CountNamesInParamTypes(*Invocation.GetArgument(), FunctionName) + (DefinitionNode.ValueDomain() ? CountNames(*DefinitionNode.ValueDomain(), FunctionName) : 0)
		- CountTypeMacroFunctionsOfName(Context, *Invocation.GetArgument(), FunctionName) - (DefinitionNode.ValueDomain() ? CountTypeMacroFunctionsOfName(Context, *DefinitionNode.ValueDomain(), FunctionName) : 0);
	if (NumOwnNames > 0)
	{
		const TArray<int32> OwnLocals = Tree.FindVisibleLocals(Analysis.CurrentScope, FunctionName);
		if (OwnLocals.Num() != 1 || Tree.Locals[OwnLocals[0]].Definition != Definition)
		{
			// TODO: a name that means another local too
			return false;
		}
	}
	CollectVisibleLocalNamesOfParams(Analysis, *Invocation.GetArgument(), FunctionName, SignatureLocalNames);
	if (DefinitionNode.ValueDomain())
	{
		CollectVisibleLocalNamesOfParamType(Analysis, *DefinitionNode.ValueDomain(), FunctionName, SignatureLocalNames);
	}
	TArray<const VerseInc::CExprIdentifierUnresolved*> SignatureLocalUses;
	if (!SignatureFindsLocals(Analysis, Local, SignatureLocalNames, SignatureLocalUses))
	{
		// TODO: a signature that names a local of the body it is written in that its own analysis does not find, or
		// what a `using` of the body has: the signature is analyzed with no state of the body
		return false;
	}

	// As the type task (LSA:9988-10139), which runs where the definition is analyzed: the parameters and the return type.
	// What it reports is reported here.
	const TQueryHandle<FFunctionSignature> SignatureHandle = Context.Execute(FunctionSignatureQuery, Analysis.Project, Definition);
	const FFunctionSignature& Signature = *SignatureHandle.Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || Signature.bParametricTypeScope)
	{
		// TODO: a signature that is not handled
		return false;
	}
	if (!Signature.PositiveType.Get()->TypeVariables.IsEmpty() && DefinitionMacroCall == nullptr)
	{
		// As the Deferred_ValidateType task of a function with type variables (LSA:10123-10129)
		FGlitchList TypeVariableGlitches;
		if (!ValidateLocalFunctionTypeVariables(Context, Analysis.Project, Definition, TypeVariableGlitches) || (bNoReturnType && !TypeVariableGlitches.Glitches.IsEmpty()))
		{
			// TODO: a check of the uses of the type variables that is not handled, and what is reported of a function
			// with no return type, of which the task runs before the body flows into the return types
			return false;
		}
		Append(Analysis.Glitches, TypeVariableGlitches);
	}
	const FGlitchList* SignatureGlitches = SignatureHandle.GetMetadataHandle<FGlitchList>().Get();
	if (NumOwnNames == 0)
	{
		if (SignatureGlitches != nullptr)
		{
			Analysis.Glitches.Glitches.Append(SignatureGlitches->Glitches);
			Analysis.Glitches.Uses.Append(SignatureGlitches->Uses);
		}
	}
	else
	{
		// The signature is analyzed with no state of the body, where the function's name is unknown: that the signature
		// depends on itself is reported in its place
		const uLang::CUTF8String UnknownName("Unknown identifier `%s`.", Declaration.Name.AsCString());
		const auto IsUnknownName = [&UnknownName](const FGlitch& Glitch)
		{
			return Glitch.Id == static_cast<uint16>(VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier) && Glitch.Message.ToStringView().StartsWith(UnknownName.ToStringView());
		};
		if (SignatureGlitches == nullptr || Algo::CountIf(SignatureGlitches->Glitches, IsUnknownName) != NumOwnNames)
		{
			// TODO: a name the signature reports another way
			return false;
		}
		for (const FGlitch& Glitch : SignatureGlitches->Glitches)
		{
			if (IsUnknownName(Glitch))
			{
				ReportGlitch(Analysis.Glitches, *DefinitionNode.Element(), VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
					uLang::CUTF8String("The signature of function `%s` depends on itself.", Declaration.Name.AsCString()));
			}
			else
			{
				Analysis.Glitches.Glitches.Add(Glitch);
			}
		}
		Analysis.Glitches.Uses.Append(SignatureGlitches->Uses);
	}

	// What the type task reports of each use of a definition in the signature: the function is around it (LSA:9862)
	TArray<const VerseInc::CExpressionBase*> ReturnTypeValues;
	{
		FDefinitionUse Use = MakeDefinitionUse(Analysis);
		Use.EnclosingDefinitions.Add(Definition);
		FEnclosingFunctionStates States;
		FTypeExpressionScope SignatureScope;
		if (!GetLocalFunctionScope(Context, Analysis.Project, Declaration, States, SignatureScope))
		{
			return false;
		}
		TArray<FTypePositionValue> Values;
		TArray<FMapKeyUse> MapKeys;
		TArray<FTypeOperandUse> Operands;
		TArray<const VerseInc::CExprIdentifierUnresolved*> BodyFunctionUses;
		SignatureScope.Glitches = nullptr;
		SignatureScope.UseChecks = &Use;
		SignatureScope.Values = &Values;
		SignatureScope.MapKeys = &MapKeys;
		SignatureScope.Operands = &Operands;
		SignatureScope.BodyFunctionUses = &BodyFunctionUses;
		FFunctionSignature Checked;
		AnalyzeFunctionSignature(Context, Analysis.Project, SignatureScope, DefinitionNode, Definition, Checked);
		if (Checked.Kind != EFunctionSignatureKind::HasSignature)
		{
			// TODO: a check of a use that is not handled (RequireUsable)
			return false;
		}
		for (const FTypePositionValue& Value : Values)
		{
			if (!DefinitionNode.ValueDomain() || !IsUnderTypeFormers(*DefinitionNode.ValueDomain(), *Value.Node) || !IsArithmeticOfNames(*Value.Node, false)
				|| !IsValueInTypePosition(Context, SignatureScope, *Value.Node) || !Value.NegativeType.IsNullOrEmpty() || Value.bTypeNotHandled)
			{
				// TODO: a value written where the type of a parameter is, which is analyzed as an expression where a
				// parameter after it has no type yet (LSA:9423), and in the return type any value but arithmetic of names
				// and numbers under array, map and option formers
				return false;
			}
			ReturnTypeValues.Add(Value.Node);
		}

		// As the tasks ValidateMapKeyType (LSA:15243-15280) and ValidateNonAttributeType (LSA:24382-24403) queue of the
		// types of the signature, where the analysis of the type did not make the check
		for (const FMapKeyUse& MapKey : MapKeys)
		{
			FGlitchList KeyGlitches;
			if (!ValidateMapKeyUse(Context, Analysis.Project, SignatureScope, MapKey, KeyGlitches))
			{
				return false;
			}
			Append(Analysis.Glitches, KeyGlitches);
		}
		for (const FTypeOperandUse& Operand : Operands)
		{
			FGlitchList OperandGlitches;
			if (!ValidateTypeOperandUse(Context, Analysis.Project, Operand, OperandGlitches))
			{
				// TODO: a super class list that is not handled (SuperTypesQuery)
				return false;
			}
			Append(Analysis.Glitches, OperandGlitches);
		}
		if (BodyFunctionUses.Num() != SignatureLocalUses.Num()
			|| BodyFunctionUses.ContainsByPredicate([&SignatureLocalUses](const VerseInc::CExprIdentifierUnresolved* Use) { return !SignatureLocalUses.Contains(Use); }))
		{
			// TODO: a name of a function of the body that the signature analyzes another way than as that function
			return false;
		}
	}

	// As ValidateDefinitionIdentifier of each parameter (LSA:9196)
	for (const FFunctionMember& Member : Context.Execute(FunctionMembersQuery, Definition).Get()->Members)
	{
		const TQueryHandle<FDefinitionValidation> Name = Context.Execute(DefinitionNameQuery, Analysis.Project, Member.Definition);
		if (Name.Get()->bNotHandled)
		{
			return false;
		}
		if (const FGlitchList* NameGlitches = Name.GetMetadataHandle<FGlitchList>().Get())
		{
			Analysis.Glitches.Glitches.Append(NameGlitches->Glitches);
		}
	}

	const FFunctionType& NegativeType = *Signature.NegativeType.Get();
	const FFunctionType& PositiveType = *Signature.PositiveType.Get();
	if (bPublic && (!HasNoDefinition(PositiveType.ParamsType) || !HasNoDefinition(PositiveType.ReturnType)))
	{
		// TODO: a public function whose type has a definition that is less accessible (DetectInaccessibleTypeDependencies,
		// LSA:1606-1637, 10293-10299): with the access checks of a type
		return false;
	}

	// As the Deferred_ValidateAttributes task of a function with no `diverges` (LSA:9888-9943): no function of a body is
	// native here, so `converges` is not allowed on one with a body. What the task of `suspends` reports (LSA:10266-10281)
	// the signature has reported.
	const FFunctionDefinitionEffects DefinitionEffects = GetFunctionDefinitionEffects(Context, *Analysis.Scope.Get(), *Context.Execute(BuiltInTableQuery).Get(), DefinitionNode, Invocation, nullptr);
	if (DefinitionEffects.DefaultEffects[EVerseEffect::Diverges] && !DefinitionEffects.Effects[EVerseEffect::Diverges] && DefinitionNode.Value())
	{
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidEffectDeclaration, "The 'converges' effect is only allowed on native functions.");
	}

	// The definee has the return type, and the name and the definition the function's (LSA:10104, 10136-10138). The
	// invocation and the name stay as they are, an identifier that means nothing.
	FAnalyzedFunctionDefinition FunctionDefinition;
	FunctionDefinition.Function = Definition;
	FAnalyzedInvocation Definee;
	Definee.CallsiteBracketStyle = static_cast<uint8>(Invocation._CallsiteBracketStyle);
	Definee.Callee = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_Unresolved, GetSourceId(Analysis, *Identifier), IsMapped(*Identifier), Signature.PositiveType);
	FEnclosingFunctionStates ParamStates;
	FTypeExpressionScope ParamScope;
	if (!GetLocalFunctionScope(Context, Analysis.Project, Declaration, ParamStates, ParamScope))
	{
		return false;
	}
	// What is written in the parentheses sees the function's own type variables
	FFunctionState OwnState;
	if (!MakeBodyFunctionState(Context, Analysis.Project, Definition, OwnState))
	{
		return false;
	}
	OwnState.Enclosing = ParamScope.Function;
	ParamScope = ParamScope.MakeFunctionScope(OwnState);
	FLocalFunctionParams Params{Analysis, Signature, ParamScope, Definition, FunctionScope};
	if (!Params.AddParams(*Invocation.GetArgument(), Definee.Argument) || Params.NumParams != Signature.Params.Num())
	{
		return false;
	}

	// The function of a `type{..}` in the return type is analyzed as one in the type of a parameter is
	const int32 NumReturnTypeDefaults = DefinitionNode.ValueDomain() ? CountParameterDefaults(Context, *DefinitionNode.ValueDomain()) : 0;
	int32 NumReturnTypeDefaultsAnalyzed = 0;
	if (NumReturnTypeDefaults > 0 && !Params.AnalyzeTypeMacroDefaults(*DefinitionNode.ValueDomain(), NumReturnTypeDefaultsAnalyzed))
	{
		return false;
	}
	if (Params.NumDefaults + NumReturnTypeDefaultsAnalyzed != CountParameterDefaults(Context, *Invocation.GetArgument()) + NumReturnTypeDefaults)
	{
		// TODO: a default that is not analyzed above: of a parameter of a parameter that is a function, and of the function
		// of a `type{..}` in the type of such a parameter or in a `type{..}`
		return false;
	}
	FunctionDefinition.Element = Tree.AddInvocation(VerseInc::EAstNodeType::Invoke_Invocation, GetSourceId(Analysis, Invocation), IsMapped(Invocation), PositiveType.ReturnType, Definee);

	// A value written where the return type is. The type task analyzes the return type as an expression in the function,
	// once every parameter and type variable has its type (LSA:10028-10036), and what is no type there is the unknown type
	// (GetTypeTypes), which the signature has of it
	if (!ReturnTypeValues.IsEmpty())
	{
		FFunctionState FunctionState;
		if (!MakeBodyFunctionState(Context, Analysis.Project, Definition, FunctionState))
		{
			return false;
		}
		FunctionState.Enclosing = Analysis.FunctionState;

		TGuardValue<TQueryHandle<FDefinition>> FunctionGuard(Analysis.Function, Definition);
		TGuardValue<TQueryHandle<FScope>> ScopeGuard(Analysis.Scope, Context.Execute(ScopeQuery, MakeFunctionScopeKey(Definition)));
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, FunctionScope);
		TGuardValue<FFunctionState*> FunctionStateGuard(Analysis.FunctionState, &FunctionState);

		const FExprCtx ValueExprCtx = MakeDefaultExprCtx(Context).WithResultIsUsedAsType(Context.Execute(BuiltInTableQuery).Get()->EffectSets, Analysis.UploadedAtFNVersion);
		for (const VerseInc::CExpressionBase* Value : ReturnTypeValues)
		{
			int32 ValueNode = -1;
			FTypeTypes ValueTypes;
			if (!AnalyzeExpression(Analysis, *Value, ValueExprCtx, ValueNode) || !GetTypeTypes(Analysis, ValueNode, ValueTypes))
			{
				return false;
			}
			if (ValueTypes.Tag != ETypeTypesTag::NotFunction && ValueTypes.Tag != ETypeTypesTag::Error)
			{
				// TODO: a value that denotes a type
				return false;
			}
		}
	}

	// As ProcessFunctionBody (LSA:10306-10339), which runs where the definition is analyzed: _Context._Function is the
	// function, and _Context._Scope is it too, whose definitions its parameters are. Everything else of the context is that
	// of the definition.
	if (DefinitionMacroCall != nullptr)
	{
		// As the body task of a function with no return type whose body is a macro that defines a type or a module: the
		// macro reads nothing of the signature and defines nothing here, so the body is its error, of which
		// ValidateFunctionBody reports nothing (LSA:9756-9777)
		TGuardValue<TQueryHandle<FDefinition>> FunctionGuard(Analysis.Function, Definition);
		TGuardValue<TQueryHandle<FScope>> ScopeGuard(Analysis.Scope, Context.Execute(ScopeQuery, MakeFunctionScopeKey(Definition)));
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, FunctionScope);

		FMacroCallDefinitionContext BodyMacroCallDefinitionContext;
		BodyMacroCallDefinitionContext.bIsExplicitlyTypedFunctionBody = false;
		FExprArgs BodyExprArgs;
		BodyExprArgs.MacroCallDefinitionContext = &BodyMacroCallDefinitionContext;
		int32 BodyNode = -1;
		if (!MaybeAppendAttributesNotAllowedError(Analysis, *DefinitionMacroCall) || !AnalyzeDefinitionMacroCall(Analysis, *DefinitionMacroCall, BodyExprArgs, BodyNode)
			|| Tree.Nodes[BodyNode].GetNodeType() != VerseInc::EAstNodeType::Error_)
		{
			return false;
		}
		FunctionDefinition.Value = BodyNode;
	}
	else if (DefinitionNode.Value())
	{
		FFunctionState FunctionState;
		if (!MakeBodyFunctionState(Context, Analysis.Project, Definition, FunctionState))
		{
			return false;
		}
		FunctionState.Enclosing = Analysis.FunctionState;

		TGuardValue<TQueryHandle<FDefinition>> FunctionGuard(Analysis.Function, Definition);
		TGuardValue<TQueryHandle<FScope>> ScopeGuard(Analysis.Scope, Context.Execute(ScopeQuery, MakeFunctionScopeKey(Definition)));
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, FunctionScope);
		TGuardValue<FFunctionState*> FunctionStateGuard(Analysis.FunctionState, &FunctionState);

		// The return type the body is analyzed with: of a function with no return type a flow type of this analysis
		// (LSA:10062-10070), which the task of the definition runs the body with where the definition is analyzed
		// (StrongConnectFunctionVertex, LSA:10353-10366)
		TQueryHandle<FType> NegativeReturnType = NegativeType.ReturnType;
		if (bNoReturnType)
		{
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			NegativeReturnType = CreateFlowType(Relation, ETypePolarity::Negative);
			AddFlowEdges(Relation, NegativeReturnType, CreateFlowType(Relation, ETypePolarity::Positive));
		}

		FAllowedEffects BodyAllowedEffects(NegativeType.Effects);
		if (!NegativeType.Effects[EVerseEffect::Decides])
		{
			BodyAllowedEffects.DecidesContext = EDecidesContext::DecidesForbiddenByFunction;
		}
		FExprCtx BodyExprCtx = ExprCtx;
		BodyExprCtx.ReturnContext &= ~EReturnContext::ReturnIsDisallowedInTypePosition;
		BodyExprCtx = BodyExprCtx.WithResultIsReturned(NegativeReturnType, GetNormalType(Analysis, NegativeReturnType).Get()->Kind).With(BodyAllowedEffects);

		FMacroCallDefinitionContext BodyMacroCallDefinitionContext;
		BodyMacroCallDefinitionContext.bIsExplicitlyTypedFunctionBody = !bNoReturnType;
		FExprArgs BodyExprArgs;
		BodyExprArgs.MacroCallDefinitionContext = &BodyMacroCallDefinitionContext;

		// The body of a function with a return type is analyzed as any body is, and that of one with no return type as
		// the body it is written in (LSA:10344-10355)
		TGuardValue<bool> FormsNotImplementedGuard(Analysis.bFormsNotImplemented, Analysis.bFormsNotImplemented && bNoReturnType);
		int32 BodyNode = -1;
		if (!AnalyzeExpression(Analysis, *DefinitionNode.Value(), BodyExprCtx, BodyNode, BodyExprArgs))
		{
			return false;
		}

		if (bNoReturnType)
		{
			// As ValidateFunctionBody of a function with no return type (LSA:9757-9778)
			FConditionalSkipFlags SkipFlags;
			if (!ValidateControlFlow(Analysis, BodyNode, SkipFlags)
				|| !ConstrainExpressionToType(Analysis, BodyNode, NegativeReturnType, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleReturnValue, "This function returns", "the function body's result"))
			{
				return false;
			}

			// Only a function that evaluates to a type may leave out its return type: a parametric type
			const bool bUnknown = IsUnknownType(Analysis, Tree.Nodes[BodyNode].ResultType);
			FTypeTypes BodyTypes;
			if (!bUnknown && (!MaybeFunctionTypes(Analysis, BodyNode, BodyTypes) || (BodyTypes.Tag != ETypeTypesTag::Type && BodyTypes.Tag != ETypeTypesTag::Error)))
			{
				// TODO: a body that evaluates to no type, ErrSemantic_InvalidReturnType, "Missing return type for function.":
				// the signature has the return types of a body that reads as a type alone
				return false;
			}
		}
		// As ValidateFunctionBody (LSA:9704-9779), of a function with a return type
		else if (IsExternalPackage(*Analysis.Scope.Get()))
		{
			// If this package is external the function body must be a single external{} macro: no type is applied to it
			if (Tree.Nodes[BodyNode].GetNodeType() != VerseInc::EAstNodeType::External)
			{
				ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedExternal);
			}
		}
		else
		{
			// Validate control flow before inserting possibly unreachable functor applications for the implicit return
			FConditionalSkipFlags SkipFlags;
			if (!ValidateControlFlow(Analysis, BodyNode, SkipFlags))
			{
				return false;
			}

			// If the body returns unconditionally its type is ignored, and no type is applied to it
			if (SkipFlags.Unconditional != ESkipFlags::Return)
			{
				// Validate the body's result against the return type
				if (!ApplyTypeToExpression(Analysis, NegativeType.ReturnType, PositiveType.ReturnType, BodyNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleReturnValue,
						"This function returns", "the function body's result", BodyNode))
				{
					return false;
				}

				// The right side of the definition is the clause for block bodies; a bare expression otherwise
				const SVstNodeRef RightVstNode = GetRightVstNode(DefinitionNode);
				if (!RightVstNode.Member.IsNullOrEmpty())
				{
					Tree.SetMappedVstNode(BodyNode, RightVstNode);
				}
			}
		}
		FunctionDefinition.Value = BodyNode;
	}

	// TODO: what the function captures of the scopes around it (MaybeAddCapture, LSA:13521-13533): with the first reader
	// of the captures

	// The CExprFunctionDefinition takes the place of the definition, with its mapping (LSA:9879-9885)
	OutNode = Tree.AddFunctionDefinition(GetSourceId(Analysis, DefinitionNode), IsMapped(DefinitionNode), Signature.PositiveType, FunctionDefinition);
	return true;
}
