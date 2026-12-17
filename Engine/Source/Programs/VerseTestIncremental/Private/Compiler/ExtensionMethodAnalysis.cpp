// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExtensionMethodAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"
#include "Templates/UnrealTemplate.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

bool GetExtensionFieldAccessorKind(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& DefinitionHandle,
	EExtensionFieldAccessorKind& OutKind)
{
	OutKind = EExtensionFieldAccessorKind::Function;
	const FDefinition& Definition = *DefinitionHandle.Get();
	if (IsBuiltIn(Definition))
	{
		OutKind = Definition.BuiltIn.Get()->ExtensionFieldAccessorKind;
		return true;
	}
	if (!IsSourceMember(Definition) || Definition.Kind != EDeclarationKind::Function)
	{
		return true;
	}
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, DefinitionHandle).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature)
	{
		// TODO: a function whose signature is not handled
		return false;
	}
	OutKind = Signature.ExtensionFieldAccessorKind;
	return true;
}

// The type of `Self`, as CExprSelf has it: the class. Null if not handled.
static TQueryHandle<FType> GetSelfType(FExpressionAnalysis& Analysis)
{
	const FDeclaredType& Declared = *Analysis.Context.Execute(DeclaredTypeQuery, Analysis.Project, Analysis.Self).Get();
	if (Declared.Kind != ETypeExpressionKind::IsType || GetNormalType(Declared.PositiveType).Get()->Kind != ETypeKind::Class)
	{
		// TODO: the class of a parametric type, and a class that is not handled (DeclaredTypeQuery)
		return TQueryHandle<FType>();
	}
	return Declared.PositiveType;
}

// As SetMakeTupleResultType of the tuple CreateExtensionArguments makes (LSA:16424-16435, 16468-16479): FirstType is the
// type of its first element. An error has the unknown type.
static TQueryHandle<FType> GetExtensionTupleType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& FirstType, int32 Argument)
{
	IQueryContext& Context = Analysis.Context;
	const FAnalyzedNode& ArgumentNode = Analysis.Tree.Nodes[Argument];
	const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);

	FTypeList Elements;
	Elements.Types.Add(FirstType.IsNullOrEmpty() ? UnknownType : FirstType);
	Elements.Types.Add(ArgumentNode.ResultType.IsNullOrEmpty() ? UnknownType : ArgumentNode.ResultType);

	// As GetFirstNamedIndex: the argument is the one element that can be named
	const int32 FirstNamedIndex = ArgumentNode.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed ? 1 : 2;
	return Context.Execute(TupleTypeQuery, MoveTemp(Elements), FirstNamedIndex);
}

bool GetExtensionArgumentsType(FExpressionAnalysis& Analysis, int32 CalleeContext, int32 Argument, TQueryHandle<FType>& OutType)
{
	OutType = TQueryHandle<FType>();
	if (CalleeContext != -1)
	{
		// A reference is read already (ResolveIdentifierToDefinitions)
		OutType = GetExtensionTupleType(Analysis, Analysis.Tree.Nodes[CalleeContext].ResultType, Argument);
		return true;
	}
	if (Analysis.Self.Identity.IsZero())
	{
		return true;
	}
	const TQueryHandle<FType> SelfType = GetSelfType(Analysis);
	if (SelfType.IsNullOrEmpty())
	{
		return false;
	}
	OutType = GetExtensionTupleType(Analysis, SelfType, Argument);
	return true;
}

bool AddExtensionArgument(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Invocation, int32 CalleeContext, int32 Argument, int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	OutNode = -1;

	int32 ExtensionArgument = CalleeContext;
	TQueryHandle<FType> ExtensionType;
	if (CalleeContext != -1)
	{
		ExtensionType = Tree.Nodes[CalleeContext].ResultType;
	}
	else
	{
		if (Analysis.Self.Identity.IsZero())
		{
			return true;
		}
		ExtensionType = GetSelfType(Analysis);
		if (ExtensionType.IsNullOrEmpty())
		{
			return false;
		}

		// The CExprSelf has no mapping
		ExtensionArgument = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_Self, GetSourceId(Analysis, Invocation), false, ExtensionType);
	}

	// a0.callee(a1, a2, ..) => callee(a0, (a1, a2, ..)): the tuple is at the place of the call
	const int32 Elements[] = {ExtensionArgument, Argument};
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, GetSourceId(Analysis, Invocation), true, GetExtensionTupleType(Analysis, ExtensionType, Argument), MakeArrayView(Elements));
	return true;
}

bool UseExtensionArgument(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Invocation, FAnalyzedInvocation& InOutInvocation)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	if (Tree.Nodes[InOutInvocation.Callee].GetNodeType() != VerseInc::EAstNodeType::Identifier_Function)
	{
		return true;
	}
	const FAnalyzedIdentifier Callee = Tree.GetIdentifier(InOutInvocation.Callee);
	EExtensionFieldAccessorKind AccessorKind = EExtensionFieldAccessorKind::Function;
	if (!GetExtensionFieldAccessorKind(Analysis.Context, Analysis.Project, Callee.Definition, AccessorKind))
	{
		return false;
	}
	if (AccessorKind != EExtensionFieldAccessorKind::ExtensionMethod)
	{
		return true;
	}

	int32 ExtensionArgument = -1;
	if (!AddExtensionArgument(Analysis, Invocation, Callee.Context, InOutInvocation.Argument, ExtensionArgument) || ExtensionArgument == -1)
	{
		// A lookup finds an extension method by a context or from inside a class alone
		return false;
	}
	InOutInvocation.Argument = ExtensionArgument;

	if (Callee.Context != -1)
	{
		// Context is the explicit extension argument, and is now in the arguments
		const FAnalyzedNode CalleeNode = Tree.Nodes[InOutInvocation.Callee];
		const TArray<FInstantiatedTypeVariable> TypeVariables(Tree.GetInstantiatedTypeVariables(InOutInvocation.Callee));
		FAnalyzedIdentifier NoContext = Callee;
		NoContext.Context = -1;
		InOutInvocation.Callee = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Function, CalleeNode.Source, CalleeNode.bMapped, CalleeNode.ResultType, NoContext, TypeVariables);
		Tree.Nodes[InOutInvocation.Callee].Effects = CalleeNode.Effects;
	}
	return true;
}
