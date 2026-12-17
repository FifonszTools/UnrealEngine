// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypeMacroDefaultQueries.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/ParameterDefaultQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
static constexpr uint32 GTypeMacroDefaultsQueryVersion = 1;

static void RegisterTypeMacroDefaultQueries(IQuerySession& Session)
{
	AddExpressionAnalysis(Session.RegisterQuery(&TypeMacroDefaultsQuery, "TypeMacroDefaultsQuery")
			.AddVersion(GTypeMacroDefaultsQueryVersion));
}
static const FQueryRegistrar GTypeMacroDefaultQueriesRegistrar(&RegisterTypeMacroDefaultQueries);

namespace
{

// Where the defaults of the `type{..}` macros in the type of a declaration are analyzed
struct FTypeMacroDefaultScope
{
	// Where the type of the declaration is analyzed: in the function of a return type
	FTypeExpressionScope TypeScope;

	// The function whose return type has the macro, and what is known of it. Null of any other.
	TQueryHandle<FDefinition> Function;
	FFunctionState* FunctionState = nullptr;

	// As _Context._DataMembers: the data whose value domain has the macro
	TArray<TQueryHandle<FDefinition>> DataMembers;
};

// The definition that is the expression of Node, if Node is a `type{..}` of one. Null of any other node.
const VerseInc::CExprDefinition* GetTypeMacroDefinition(IQueryContext& Context, const VerseInc::CAstNode& Node)
{
	if (Node.GetNodeType() != VerseInc::EAstNodeType::MacroCall)
	{
		return nullptr;
	}
	const VerseInc::CExpressionBase* Value = GetTypeMacroValue(Context, static_cast<const VerseInc::CExprMacroCall&>(Node));
	return Value != nullptr && Value->GetNodeType() == VerseInc::EAstNodeType::Definition ? static_cast<const VerseInc::CExprDefinition*>(Value) : nullptr;
}

// How many defaults the parameters and the return type of Function, the definition of a `type{..}`, have at and under them
int32 CountFunctionDefaults(IQueryContext& Context, const VerseInc::CExprDefinition& Function)
{
	return (Function.Element() ? CountParameterDefaults(Context, *Function.Element()) : 0) + (Function.ValueDomain() ? CountParameterDefaults(Context, *Function.ValueDomain()) : 0);
}

// How many defaults the definitions of the `type{..}` macros at and under Node have. A definition in a macro that is no
// `type{..}` is none: it is a definition of the scope the macro is analyzed in.
int32 CountTypeMacroDefaults(IQueryContext& Context, const VerseInc::CAstNode& Node)
{
	if (const VerseInc::CExprDefinition* Function = GetTypeMacroDefinition(Context, Node))
	{
		return CountFunctionDefaults(Context, *Function);
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && !IsTypeMacroCall(Context, static_cast<const VerseInc::CExprMacroCall&>(Node)))
	{
		return 0;
	}

	int32 Count = 0;
	Node.VisitChildrenLambda([&Count, &Context](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		Count += CountTypeMacroDefaults(Context, Child);
	});
	return Count;
}

// The name of each definition at and under Node, the parameters of a function: not of what is under a type or a default
void AddParameterNames(const VerseInc::CAstNode& Node, TArray<uLang::CUTF8StringView>& OutNames)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		OutNames.Add(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText());
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Node);
		if (Definition.Element())
		{
			AddParameterNames(*Definition.Element(), OutNames);
		}
		return;
	}
	Node.VisitChildrenLambda([&OutNames](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		AddParameterNames(Child, OutNames);
	});
}

// Whether an identifier at or under Node has one of Names
bool NamesAny(const VerseInc::CAstNode& Node, const TArray<uLang::CUTF8StringView>& Names)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && Names.Contains(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText()))
	{
		return true;
	}

	bool bNames = false;
	Node.VisitChildrenLambda([&Names, &bNames](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bNames = bNames || NamesAny(Child, Names);
	});
	return bNames;
}

// The default of the definition ParamAst in the parameters of the function of a `type{..}` in the type of Definition, whose
// scope is FunctionScope and whose effects are FunctionEffects: it is to have the types NegativeType and PositiveType, and
// what is reported of it goes into OutGlitches. False if not handled.
bool AnalyzeDefault(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const FTypeMacroDefaultScope& Where,
	const TQueryHandle<FScope>& FunctionScope, const FEffectSet& FunctionEffects, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType,
	const VerseInc::CExprDefinition& ParamAst, FGlitchList& OutGlitches)
{
	const FDefinition& Declaration = *Definition.Get();

	// As the context the task is queued with: that of the `type{..}`, where _Context._Scope is the function of the `type`
	// (LSA:8170-8182, 9990)
	FAnalyzedExpression Tree;
	Tree.Member = Declaration.Node.Member;
	FExpressionAnalysis Analysis{Context, Project, Declaration.Node, FunctionScope, GetUploadedAtFNVersion(*FunctionScope.Get()), Where.DataMembers, Tree, OutGlitches};
	Analysis.Function = Where.Function;
	Analysis.FunctionState = Where.FunctionState;

	// _Context._Self alone is read of the context the declaration is a member in
	FExprCtx MemberExprCtx;
	if (!GetMemberContext(Context, Project, Declaration.Scope, MemberExprCtx, Analysis.Self))
	{
		return false;
	}

	// Allow at least the function's effects to apply to the default expression: of them `transacts` alone. The function
	// is that of the `type`.
	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	const FExprCtx ExprCtx = MakeDefaultExprCtx(Context).With(FAllowedEffects(FunctionEffects & EffectSets.Transacts)).WithResultIsUsed(NegativeType);

	CollectLocals(Analysis, ParamAst);
	int32 ValueNode = -1;
	if (!AnalyzeExpression(Analysis, *ParamAst.Value(), ExprCtx, ValueNode)
		|| !ApplyTypeToExpression(Analysis, NegativeType, PositiveType, ValueNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			"This parameter expects to have a default of", "this default value", ValueNode)
		|| !CheckLocals(Analysis))
	{
		return false;
	}
	Tree.Root = ValueNode;
	return ReplaceFlowTypes(Analysis);
}

// As the task of AnalyzeParam of the default of a parameter (LSA:9563-9597), of each parameter of Function, the definition
// of a `type{..}` in the type of Definition. How many defaults are analyzed: what they report goes into OutGlitches.
int32 AnalyzeFunctionDefaults(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const FTypeMacroDefaultScope& Where,
	const VerseInc::CExprDefinition& Function, FGlitchList& OutGlitches)
{
	if (!IsFunctionTypeDefinition(Context, Where.TypeScope, Function))
	{
		// Not handled: the TODOs are in IsFunctionTypeDefinition
		return 0;
	}

	// The types of the parameters: what the signature reports and checks, the type of the declaration has reported and checked
	FTypeExpressionScope SilentScope = Where.TypeScope;
	SilentScope.Glitches = nullptr;
	SilentScope.UseChecks = nullptr;
	SilentScope.Values = nullptr;
	FFunctionSignature Signature;
	AnalyzeFunctionSignature(Context, Project, SilentScope, Function, TQueryHandle<FDefinition>(), Signature);
	if (Signature.Kind != EFunctionSignatureKind::HasSignature)
	{
		// Not handled: the TODOs are in AnalyzeFunctionSignature
		return 0;
	}

	// As CreateFunction (LSA:9737): the function is a scope in the one its definition is written in
	const TQueryHandle<FScope> FunctionScope = GetFunctionScope(Context, MakeAstNodeRef(Where.TypeScope.Root, Function), Where.TypeScope.Scope);

	TArray<uLang::CUTF8StringView> ParamNames;
	AddParameterNames(*Function.Element(), ParamNames);

	int32 NumAnalyzed = 0;
	const auto Analyze = [&](const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType, const VerseInc::CExprDefinition& ParamAst)
	{
		if (NamesAny(*ParamAst.Value(), ParamNames))
		{
			// TODO: a default that names a parameter of the function of the `type`, whose type no query has
			return;
		}

		FGlitchList DefaultGlitches;
		if (AnalyzeDefault(Context, Project, Definition, Where, FunctionScope, Signature.Effects, NegativeType, PositiveType, ParamAst, DefaultGlitches))
		{
			Append(OutGlitches, DefaultGlitches);
			++NumAnalyzed;
		}
	};

	for (const FFunctionParam& Param : Signature.Params)
	{
		const VerseInc::CExpressionBase* ParamNode = Param.Node.Member.IsNullOrEmpty() ? nullptr : Param.Node.Get();
		if (ParamNode == nullptr || ParamNode->GetNodeType() != VerseInc::EAstNodeType::Definition || !static_cast<const VerseInc::CExprDefinition&>(*ParamNode).Value())
		{
			continue;
		}
		if (!Param.ImplicitParam.IsNullOrEmpty())
		{
			// TODO: the default of an explicit type parameter, whose types are those of its type variable: with the
			// defaults of the parameters of a parametric type
			continue;
		}
		Analyze(Param.NegativeType, Param.PositiveType, static_cast<const VerseInc::CExprDefinition&>(*ParamNode));
	}

	// The task of the default of a parameter of a parameter that is a function is queued all the same
	for (const FInnerParamDefault& Default : Signature.InnerDefaults)
	{
		Analyze(Default.NegativeType, Default.PositiveType, static_cast<const VerseInc::CExprDefinition&>(*Default.Node.Get()));
	}

	// TODO: the default of a parameter with no definition of the function, and of the function of a `type` in the type of
	// a parameter or in the return type
	return NumAnalyzed;
}

// The defaults of each `type{..}` at and under Node, an expression of the type of Definition. How many are analyzed.
int32 AnalyzeDefaultsUnder(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const FTypeMacroDefaultScope& Where,
	const VerseInc::CAstNode& Node, FGlitchList& OutGlitches)
{
	if (const VerseInc::CExprDefinition* Function = GetTypeMacroDefinition(Context, Node))
	{
		return CountFunctionDefaults(Context, *Function) > 0 ? AnalyzeFunctionDefaults(Context, Project, Definition, Where, *Function, OutGlitches) : 0;
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && !IsTypeMacroCall(Context, static_cast<const VerseInc::CExprMacroCall&>(Node)))
	{
		return 0;
	}

	int32 NumAnalyzed = 0;
	Node.VisitChildrenLambda([&](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		NumAnalyzed += AnalyzeDefaultsUnder(Context, Project, Definition, Where, Child, OutGlitches);
	});
	return NumAnalyzed;
}

// As AnalyzeDefaultsUnder, of Node at or under the parameters of the function Definition: the defaults of each `type{..}`
// in the type of a parameter, as CountParameterDefaults counts them. The default of a parameter is none.
int32 AnalyzeDefaultsInParameters(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const FTypeMacroDefaultScope& Where,
	const VerseInc::CAstNode& Node, FGlitchList& OutGlitches)
{
	if (const VerseInc::CExprDefinition* Function = GetTypeMacroDefinition(Context, Node))
	{
		return CountFunctionDefaults(Context, *Function) > 0 ? AnalyzeFunctionDefaults(Context, Project, Definition, Where, *Function, OutGlitches) : 0;
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		const VerseInc::CExprDefinition& Param = static_cast<const VerseInc::CExprDefinition&>(Node);
		return (Param.Element() ? AnalyzeDefaultsInParameters(Context, Project, Definition, Where, *Param.Element(), OutGlitches) : 0)
			+ (Param.ValueDomain() ? AnalyzeDefaultsInParameters(Context, Project, Definition, Where, *Param.ValueDomain(), OutGlitches) : 0);
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && !IsTypeMacroCall(Context, static_cast<const VerseInc::CExprMacroCall&>(Node)))
	{
		return 0;
	}

	int32 NumAnalyzed = 0;
	Node.VisitChildrenLambda([&](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		NumAnalyzed += AnalyzeDefaultsInParameters(Context, Project, Definition, Where, Child, OutGlitches);
	});
	return NumAnalyzed;
}

// Where the defaults in the type of Definition are analyzed, into OutWhere. bSuperTypes: the type is the super types of the
// class Definition is. False if not handled.
bool MakeDefaultScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, bool bSuperTypes,
	FFunctionState& OutClassFunction, FFunctionState& OutFunction, FTypeMacroDefaultScope& OutWhere)
{
	const FDefinition& Declaration = *Definition.Get();
	if (bSuperTypes)
	{
		if (Declaration.Kind == EDeclarationKind::Function || !GetSuperTypeScope(Context, Project, Definition, OutClassFunction, OutWhere.TypeScope))
		{
			// TODO: a default in the super types of the class of a parametric type, which is analyzed in the function and
			// may name its type variables; the super types of a struct are an error
			return false;
		}
		return true;
	}

	if (!GetMemberScope(Context, Project, Declaration.Scope, Declaration.Node, OutClassFunction, OutWhere.TypeScope))
	{
		// Not handled: the TODO is in GetMemberScope
		return false;
	}
	if (Declaration.Kind == EDeclarationKind::Function)
	{
		// The return type is analyzed in the function, whose parameters are definitions of its scope (LSA:9990, 10015)
		if (!MakeBodyFunctionState(Context, Project, Definition, OutFunction))
		{
			return false;
		}
		OutFunction.Enclosing = OutWhere.TypeScope.Function;
		OutWhere.TypeScope = OutWhere.TypeScope.MakeFunctionScope(OutFunction);
		OutWhere.Function = Definition;
		OutWhere.FunctionState = &OutFunction;
	}
	else if (Declaration.Kind == EDeclarationKind::Data)
	{
		// The data is the data member its value domain is analyzed in (LSA:21778-21783)
		OutWhere.DataMembers.Add(Definition);
	}
	return true;
}
} // namespace

int32 AnalyzeParameterTypeMacroDefaults(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function, const VerseInc::CExpressionBase& Params,
	FGlitchList& OutGlitches)
{
	// The type of a parameter is analyzed in the function, as its return type is (LSA:9990, 10015)
	FFunctionState ClassFunction;
	FFunctionState FunctionState;
	FTypeMacroDefaultScope Where;
	if (!MakeDefaultScope(Context, Project, Function, false, ClassFunction, FunctionState, Where))
	{
		return 0;
	}
	return AnalyzeDefaultsInParameters(Context, Project, Function, Where, Params, OutGlitches);
}

void TypeMacroDefaultsQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();

	// The expressions of the type of the definition
	TArray<const VerseInc::CExpressionBase*> Types;
	bool bSuperTypes = false;
	if (Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		EDefinitionKind DefinitionKind = EDefinitionKind::Data;
		if (const VerseInc::CExprMacroCall* ClassMacro = GetClassMacroCall(Context, Declaration, ClassKind))
		{
			bSuperTypes = true;
			if (ClassMacro->Clauses().Num() > 1)
			{
				for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperType : ClassMacro->Clauses()[0].Exprs())
				{
					Types.Add(SuperType.Get());
				}
			}
		}
		else if (Declaration.Kind == EDeclarationKind::Data || Declaration.Kind == EDeclarationKind::Function)
		{
			if (DefinitionNode.ValueDomain())
			{
				Types.Add(DefinitionNode.ValueDomain().Get());
			}
		}
		else if (GetDefinitionKind(Context, Declaration, DefinitionKind) && DefinitionKind == EDefinitionKind::TypeAlias && DefinitionNode.Value())
		{
			Types.Add(DefinitionNode.Value().Get());
		}
	}

	int32 NumDefaults = 0;
	for (const VerseInc::CExpressionBase* Type : Types)
	{
		NumDefaults += CountTypeMacroDefaults(Context, *Type);
	}

	FDefinitionValidation Result;
	FGlitchList Glitches;
	if (NumDefaults > 0)
	{
		int32 NumAnalyzed = 0;
		FFunctionState ClassFunction;
		FFunctionState FunctionState;
		FTypeMacroDefaultScope Where;
		if (MakeDefaultScope(Context, Project, Definition, bSuperTypes, ClassFunction, FunctionState, Where))
		{
			for (const VerseInc::CExpressionBase* Type : Types)
			{
				NumAnalyzed += AnalyzeDefaultsUnder(Context, Project, Definition, Where, *Type, Glitches);
			}
		}
		Result.bNotHandled = NumAnalyzed != NumDefaults;
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
