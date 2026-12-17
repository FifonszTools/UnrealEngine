// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/UnionAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/CaseAnalysis.h"
#include "Compiler/ControlFlowAnalysis.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeFormerAnalysis.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UnionQueries.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The value of a union in a body: `u.A(1)`, a call whose callee is a variant

TQueryHandle<FType> GetVariantUnionType(FExpressionAnalysis& Analysis, int32 Node)
{
	const TQueryHandle<FType>& ResultType = Analysis.Tree.Nodes[Node].ResultType;
	const FFunctionType* ConstructorType = GetNormalType(Analysis, ResultType).Get()->As<FFunctionType>();
	const TQueryHandle<FType>& UnionType = ConstructorType != nullptr ? ConstructorType->ReturnType : ResultType;
	check(GetNormalType(Analysis, UnionType).Get()->Kind == ETypeKind::Union);
	return UnionType;
}

bool AnalyzeUnionVariantType(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, int32 CalleeNode, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	// As _Variant and its _Union: of a variant found in an instance of a parametric union, the instance and its variant
	const TQueryHandle<FDefinition>& Variant = Tree.GetIdentifier(CalleeNode).Definition;
	const TQueryHandle<FType> UnionType = GetVariantUnionType(Analysis, CalleeNode);
	const FUnionType& Union = *GetNormalType(Analysis, UnionType).Get()->As<FUnionType>();
	TQueryHandle<FType> DeclaredType;
	{
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		if (!GetVariantPayloadType(Relation, Union, Variant, DeclaredType))
		{
			return false;
		}
	}

	// As CUnion::AsCode and CUnionVariant::AsCode
	const uLang::CUTF8String UnionCode = AsCode(Context, Union);
	const uLang::CUTF8String VariantCode("%s.%s", UnionCode.AsCString(), Variant.Get()->Name.AsCString());

	const VerseInc::CExpressionBase& ArgExpr = *Invocation.GetArgument();
	const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>* TupleElements = ArgExpr.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple
		? &static_cast<const VerseInc::CExprMakeTuple&>(ArgExpr).GetSubExprs()
		: nullptr;

	bool bAnyDefinitionArg = false;
	if (TupleElements != nullptr)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& Sub : *TupleElements)
		{
			if (Sub->GetNodeType() == VerseInc::EAstNodeType::Definition)
			{
				bAnyDefinitionArg = true;
				break;
			}
		}
	}
	else if (ArgExpr.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		bAnyDefinitionArg = true;
	}

	if (bAnyDefinitionArg)
	{
		const TQueryHandle<FType> PrintedDeclaredType = GetPrintedType(Analysis, DeclaredType);
		if (PrintedDeclaredType.IsNullOrEmpty() || !IsMapped(ArgExpr))
		{
			// TODO: the code of a type that is not handled (IsCodeNotHandled), and an argument the desugarer made
			return false;
		}
		ReportGlitch(Analysis.Glitches, ArgExpr, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			uLang::CUTF8String("The argument for variant `%s.%s` is a binding, but a value of type %s is expected. Binding patterns are only supported directly in `case` arm payloads; nested variant patterns are not yet supported.",
				UnionCode.AsCString(), VariantCode.AsCString(), AsCode(Context, *PrintedDeclaredType.Get()).AsCString()));

		// As ReplaceNodeWithError of the callee: the argument is not analyzed, and no definition under it is made
		Tree.SetLocalsNotMade(GetPosition(Analysis, ArgExpr), GetLastPosition(Analysis, ArgExpr));
		OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), CalleeNode);
		return true;
	}

	// The payload: the argument, each element of one that is a tuple, with the context of the call. A tuple of one
	// element is its element.
	int32 PayloadNode = -1;
	if (TupleElements != nullptr)
	{
		FTypeList ElementTypes;
		TArray<int32> ElementNodes;
		for (const uLang::TSRef<VerseInc::CExpressionBase>& Sub : *TupleElements)
		{
			int32 ElementNode = -1;
			if (!AnalyzeExpression(Analysis, *Sub, ExprCtx, ElementNode))
			{
				return false;
			}
			ElementNodes.Add(ElementNode);

			// An error has the unknown type
			const TQueryHandle<FType> ElementType = Tree.Nodes[ElementNode].ResultType;
			ElementTypes.Types.Add(ElementType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown)) : ElementType);
		}
		if (ElementNodes.Num() == 1)
		{
			PayloadNode = ElementNodes[0];
		}
		else
		{
			const int32 NumElements = ElementTypes.Types.Num();
			PayloadNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, GetSourceId(Analysis, ArgExpr), IsMapped(ArgExpr),
				Context.Execute(TupleTypeQuery, MoveTemp(ElementTypes), NumElements), ElementNodes);
		}
	}
	else if (!AnalyzeExpression(Analysis, ArgExpr, ExprCtx, PayloadNode))
	{
		return false;
	}

	// An error has the unknown type, which is below every type
	const TQueryHandle<FType> ActualType = Tree.Nodes[PayloadNode].ResultType;
	if (!ActualType.IsNullOrEmpty())
	{
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		ESubtype DeclaredIsVoid = IsSubtype(Relation, DeclaredType, Context.Execute(GlobalTypeQuery, ETypeKind::Void));
		if (DeclaredIsVoid == ESubtype::NotHandled)
		{
			return false;
		}
		if (DeclaredIsVoid == ESubtype::No)
		{
			switch (IsSubtype(Relation, ActualType, DeclaredType))
			{
			case ESubtype::Yes:
				break;
			case ESubtype::No:
			{
				const TQueryHandle<FType> PrintedActualType = GetPrintedType(Analysis, ActualType);
				const TQueryHandle<FType> PrintedDeclaredType = GetPrintedType(Analysis, DeclaredType);
				if (PrintedActualType.IsNullOrEmpty() || PrintedDeclaredType.IsNullOrEmpty() || !Tree.Nodes[PayloadNode].bMapped || Tree.FindVstNode(PayloadNode) != nullptr)
				{
					// TODO: the code of a type that is not handled (IsCodeNotHandled), and a payload whose mapping is not its own
					return false;
				}
				ReportGlitch(Analysis.Glitches, *Tree.GetSource(PayloadNode), VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
					uLang::CUTF8String("The argument for variant `%s.%s` is of type %s which is incompatible with the expected type %s.",
						UnionCode.AsCString(), VariantCode.AsCString(), AsCode(Context, *PrintedActualType.Get()).AsCString(), AsCode(Context, *PrintedDeclaredType.Get()).AsCString()));
				break;
			}
			case ESubtype::NotHandled:
			default:
				return false;
			}
		}
	}

	// As the CExprMakeUnion: the tag, the payload, the union as its type and the mapping of the call
	const int32 Operands[] = {CalleeNode, PayloadNode};
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeUnion, GetSourceId(Analysis, Invocation), true, UnionType, Operands);
	return true;
}

// `case` over a union: the arms whose pattern is a variant

bool FVariantArm::HasValueSubExpr() const
{
	for (const FCasePayloadSubExpr& SubExpr : SubExprs)
	{
		if (SubExpr.ValueExpr != nullptr)
		{
			return true;
		}
	}
	return false;
}

bool FVariantArm::HasBinding() const
{
	for (const FCasePayloadSubExpr& SubExpr : SubExprs)
	{
		if (SubExpr.BindingNode != -1)
		{
			return true;
		}
	}
	return false;
}

// The arguments of a pattern that is a call: the elements of an argument that is a tuple, else the argument
static TArray<const VerseInc::CExpressionBase*> GetPatternArguments(const VerseInc::CExprInvocation& CallDomain)
{
	TArray<const VerseInc::CExpressionBase*> Arguments;
	const VerseInc::CExpressionBase& ArgExpr = *CallDomain.GetArgument();
	if (ArgExpr.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(ArgExpr).GetSubExprs())
		{
			Arguments.Add(&*SubExpr);
		}
	}
	else
	{
		Arguments.Add(&ArgExpr);
	}
	return Arguments;
}

static bool HasDefinitionArgument(const VerseInc::CExprInvocation& CallDomain)
{
	for (const VerseInc::CExpressionBase* Arg : GetPatternArguments(CallDomain))
	{
		if (Arg->GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			return true;
		}
	}
	return false;
}

// The name DeclareBindingFromArg reads of Arg (LSA:17643-17646): that of a definition whose left side is an identifier.
// Null of any other.
static const VerseInc::CExprIdentifierUnresolved* GetBindingName(const VerseInc::CExpressionBase& Arg)
{
	if (Arg.GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return nullptr;
	}
	const VerseInc::CExpressionBase* Element = static_cast<const VerseInc::CExprDefinition&>(Arg).Element().Get();
	return Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved ? static_cast<const VerseInc::CExprIdentifierUnresolved*>(Element) : nullptr;
}

static TQueryHandle<FDefinition> GetBindingDefinition(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Arg)
{
	return Analysis.Context.Execute(DefinitionQuery, MakeAstNodeRef(Analysis.Owner, Arg), TLazyQueryHandle<FScope>(Analysis.Scope), EDefinitionSite::Local);
}

// As _Context._Scope->ResolveDefinition(Name).Num() > 0 where a binding is made in ArmScope, the scope of its arm
// (LSA:17647): a local that is visible from there, of those the collection has made, which are written before the
// binding, or what the scope of the root finds, for no package
static bool IsBindingNameDefined(FExpressionAnalysis& Analysis, int32 ArmScope, const uLang::CUTF8String& Name)
{
	return !Analysis.Tree.FindVisibleLocals(ArmScope, Name.ToStringView()).IsEmpty()
		|| !Analysis.Context.Execute(ResolveDefinitionQuery, Analysis.Scope, Name, FQualifier(), TQueryHandle<FDesugaredPackage>()).Get()->Definitions.IsEmpty();
}

// The same where the bindings of an arm are declared, in the scope of the arm: a local the analysis has come to, or what the
// scope of the root finds. A local written in a pattern or a result of the `case` is made after the bindings.
static bool IsBindingNameMade(FExpressionAnalysis& Analysis, const uLang::CUTF8String& Name)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	return Tree.FindVisibleLocals(Analysis.CurrentScope, Name.ToStringView()).ContainsByPredicate([&Tree](int32 Local) { return Tree.AnalyzedLocals[Local].Node != -1; })
		|| !Analysis.Context.Execute(ResolveDefinitionQuery, Analysis.Scope, Name, FQualifier(), TQueryHandle<FDesugaredPackage>()).Get()->Definitions.IsEmpty();
}

void CollectVariantArmLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprFunctionLiteral& Arm, int32 CaseScope, TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::CExprInvocation& CallDomain = static_cast<const VerseInc::CExprInvocation&>(*Arm.Domain());
	const int32 ArmScope = Tree.AddScope(CaseScope, GetSourceId(Analysis, Arm));

	if (!HasDefinitionArgument(CallDomain))
	{
		// The pattern is analyzed as the call it is, in the scope of the `case`
		CollectChild(CallDomain, CaseScope);
	}
	else
	{
		// What is called is analyzed alone, and the value of each argument by itself, in the scope of the `case`
		if (CallDomain.GetCallee())
		{
			CollectChild(*CallDomain.GetCallee(), CaseScope);
		}
		for (const VerseInc::CExpressionBase* Arg : GetPatternArguments(CallDomain))
		{
			if (Arg->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				CollectChild(*Arg, CaseScope);
				continue;
			}
			if (GetBindingName(*Arg) != nullptr)
			{
				// A binding whose name is defined is not made. Where that is not known the analysis is not handled.
				const TQueryHandle<FDefinition> Binding = GetBindingDefinition(Analysis, *Arg);
				const uLang::CUTF8String& Name = Binding.Get()->Name;
				if (Binding.Get()->Kind == EDeclarationKind::Data
					&& (GetResolveDefinitionKind(Analysis.Context, Analysis.Scope, Name, FQualifier()) != EIdentifierLookupKind::Scope || !IsBindingNameDefined(Analysis, ArmScope, Name)))
				{
					Tree.AddLocal(Binding, ArmScope, GetPosition(Analysis, *Arg));

					// The annotation of a binding that is made is analyzed in the scope of the arm
					if (const VerseInc::CExpressionBase* ValueDomain = static_cast<const VerseInc::CExprDefinition&>(*Arg).ValueDomain().Get())
					{
						CollectChild(*ValueDomain, ArmScope);
					}
				}
			}
			if (const VerseInc::CExpressionBase* Value = static_cast<const VerseInc::CExprDefinition&>(*Arg).Value().Get())
			{
				CollectChild(*Value, CaseScope);
			}
		}
	}

	CollectChild(*Arm.Range(), ArmScope);
}

void DissolveVariantArmScope(FExpressionAnalysis& Analysis, FVariantArm& Arm)
{
	if (Arm.Scope == -1)
	{
		return;
	}
	if (Arm.Domain->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
	{
		// No binding is declared. An argument that is a definition is analyzed with the pattern, after the results.
		for (const VerseInc::CExpressionBase* Arg : GetPatternArguments(static_cast<const VerseInc::CExprInvocation&>(*Arm.Domain)))
		{
			if (Arg->GetNodeType() == VerseInc::EAstNodeType::Definition)
			{
				const int32 Position = GetPosition(Analysis, *Arg);
				Analysis.Tree.SetLocalsNotMade(Position, Position);
			}
		}
	}
	Analysis.Tree.DissolveScope(Arm.Scope);
	Arm.Scope = -1;
}

bool GetCaseUnion(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& ValueNormalType, FCaseUnion& OutUnion)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FDefinition>& Union = static_cast<const FDefinitionType&>(*ValueNormalType.Get()).Definition.Declaration;
	if (Union.IsNullOrEmpty())
	{
		// TODO: a union that is no definition of the source
		return false;
	}
	const FUnionSpecifiers& Specifiers = *Context.Execute(UnionSpecifiersQuery, Analysis.Project, Union).Get();
	if (!Specifiers.bUnion || Specifiers.Openness == EUnionOpenness::NotHandled)
	{
		// TODO: a union whose specifiers are not handled (UnionSpecifiersQuery)
		return false;
	}
	OutUnion.Union = Union;
	OutUnion.Type = ValueNormalType;
	OutUnion.bIsOpen = Specifiers.Openness == EUnionOpenness::Open;
	for (const FTypeMember& Variant : Context.Execute(TypeMembersQuery, Union).Get()->Members)
	{
		if (Variant.bNotHandled)
		{
			return false;
		}
		OutUnion.RemainingVariants.Add(Variant.Definition);
	}
	return true;
}

// As TSRef<CExprUnionPayload>::New(TSRef<CExprIdentifierData>::New(*_Program, *ValueVar), PayloadType): the payload of the
// value of the `case`, ValueVar, of ValueType. The payload has the mapping given, the value none.
static int32 AddUnionPayload(FExpressionAnalysis& Analysis, const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FDefinition>& ValueVar, const TQueryHandle<FType>& ValueType,
	const TQueryHandle<FType>& PayloadType)
{
	FAnalyzedIdentifier Subject;
	Subject.Definition = ValueVar;
	const int32 SubjectNode = Analysis.Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, Source, false, ValueType, Subject);
	return Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_UnionPayload, Source, bMapped, PayloadType, MakeArrayView(&SubjectNode, 1));
}

// The type of what argument ArgIndex of NumArgs of CallDomain, the pattern of an arm over Union, binds: the payload of the
// variant of Union the pattern names, or its element where the arguments are the elements of a payload that is a tuple, as
// ResolveVariantArmPayloads gives a binding of an unknown type (LSA:17872-17896). Null of a pattern that names no variant of
// Union, and of a variant with no payload. False if not handled.
static bool GetPatternSlotType(FExpressionAnalysis& Analysis, const FCaseUnion& Union, const VerseInc::CExprInvocation& CallDomain, int32 ArgIndex, int32 NumArgs,
	TQueryHandle<FType>& OutSlotType)
{
	IQueryContext& Context = Analysis.Context;
	OutSlotType = TQueryHandle<FType>();

	const VerseInc::CExpressionBase* Callee = CallDomain.GetCallee().Get();
	if (Callee == nullptr || Callee->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return true;
	}
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee);
	if (!Identifier.Context() || Identifier.Qualifier())
	{
		return true;
	}

	// The pattern names the union by its name, `u.N(..)`, or by a call of it, `q(int).Some(..)`. Of any other pattern the
	// binding has the unknown type until the pattern is resolved.
	const VerseInc::CExpressionBase* UnionName = Identifier.Context().Get();
	if (UnionName->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
	{
		UnionName = static_cast<const VerseInc::CExprInvocation&>(*UnionName).GetCallee().Get();
	}
	if (UnionName == nullptr || !VerseInc::IsPlainIdentifier(*UnionName, Union.Union.Get()->Name))
	{
		return true;
	}

	// The name means the union of the value: no local has it, and the scope of the root finds that union alone
	const uLang::CUTF8String& Name = Union.Union.Get()->Name;
	const TConstArrayView<TQueryHandle<FDefinition>> Named = Context.Execute(ResolveDefinitionQuery, Analysis.Scope, Name, FQualifier(), TQueryHandle<FDesugaredPackage>()).Get()->Definitions;
	if (!Analysis.Tree.FindVisibleLocals(Analysis.CurrentScope, Name.ToStringView()).IsEmpty() || Named.Num() != 1 || Named[0] != Union.Union)
	{
		return true;
	}
	TQueryHandle<FDefinition> Variant;
	for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Union.Union).Get()->Members)
	{
		if (Member.Name.ToStringView() == Identifier._Symbol.GetText())
		{
			Variant = Member.Definition;
		}
	}
	if (Variant.IsNullOrEmpty())
	{
		return true;
	}

	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	TQueryHandle<FType> PayloadType;
	if (!GetVariantPayloadType(Relation, *Union.Type.Get()->As<FUnionType>(), Variant, PayloadType))
	{
		return false;
	}
	const ESubtype PayloadIsTrue = IsSubtype(Relation, PayloadType, Context.Execute(GlobalTypeQuery, ETypeKind::True));
	if (PayloadIsTrue == ESubtype::NotHandled)
	{
		return false;
	}
	if (PayloadIsTrue == ESubtype::Yes)
	{
		return true;
	}
	const FTupleType* TupleType = GetNormalType(Analysis, PayloadType).Get()->As<FTupleType>();
	const bool bDestructured = TupleType != nullptr && NumArgs > 1 && ArgIndex < TupleType->Elements.Num();
	OutSlotType = bDestructured ? TupleType->Elements[ArgIndex] : PayloadType;
	return true;
}

// As DeclareBindingFromArg (LSA:17642-17687) of Arg, an argument of the pattern of an arm, in the scope of the arm: the
// binding, its type and its definition into SubExpr. SlotType: the type of what the argument binds, null if not known.
// False if not handled.
static bool DeclareBindingFromArg(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Arg, const TQueryHandle<FDefinition>& ValueVar, const TQueryHandle<FType>& ValueType,
	const TQueryHandle<FType>& SlotType, FCasePayloadSubExpr& SubExpr)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	const VerseInc::CExprIdentifierUnresolved* NameId = GetBindingName(Arg);
	if (NameId == nullptr)
	{
		return true;
	}
	const VerseInc::CExprDefinition& Def = static_cast<const VerseInc::CExprDefinition&>(Arg);
	const TQueryHandle<FDefinition> Binding = GetBindingDefinition(Analysis, Arg);
	if (NameId->Qualifier() || NameId->Context() || NameId->HasAttributes() || Def.HasAttributes() || Def.IsNamed() || Binding.Get()->Kind != EDeclarationKind::Data)
	{
		// TODO: a binding whose name has a qualifier, a context or attributes, which DeclareBindingFromArg does not read:
		// with the qualifiers and the attributes of a definition in a control scope
		return false;
	}
	const uLang::CUTF8String& Name = Binding.Get()->Name;
	if (GetResolveDefinitionKind(Context, Analysis.Scope, Name, FQualifier()) != EIdentifierLookupKind::Scope)
	{
		// TODO: a name whose lookup from the scope of the root is not handled (GetResolveDefinitionKind)
		return false;
	}

	// The collection made no local of a binding whose name is defined
	const int32 Local = Tree.FindLocal(Binding);
	if (Local == -1)
	{
		if (!IsBindingNameMade(Analysis, Name))
		{
			// TODO: a name the collection found as a local of a pattern or a result of the `case`, which the legacy analyzer
			// makes after the binding: the binding is made, and the conflict is the other local's
			return false;
		}
		ReportGlitch(Analysis.Glitches, Arg, VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousDefinition,
			uLang::CUTF8String("The pattern binding `%s` conflicts with an existing definition. Rename the binding, or match against a value.", Name.AsCString()));
		return true;
	}
	if (Tree.Locals[Local].Scope != Analysis.CurrentScope || Tree.AnalyzedLocals[Local].Node != -1)
	{
		return false;
	}

	const VerseInc::CExpressionBase* TypeAst = Def.ValueDomain().Get();
	const int32 NumGlitches = Analysis.Glitches.Glitches.Num();
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> BoundType;
	int32 AnnotationNode = -1;
	if (TypeAst != nullptr && !AnalyzeLocalValueDomain(Analysis, *TypeAst, NegativeType, BoundType))
	{
		// Not a type the type expression analysis has: as an expression (LSA:17660-17666), which the binding then owns
		const FExprCtx TypeExprCtx = MakeDefaultExprCtx(Context).WithResultIsUsedAsType(Context.Execute(BuiltInTableQuery).Get()->EffectSets, Analysis.UploadedAtFNVersion);
		FTypeTypes TypeTypes;
		if (!AnalyzeExpression(Analysis, *TypeAst, TypeExprCtx, AnnotationNode) || !GetTypeTypes(Analysis, AnnotationNode, TypeTypes))
		{
			return false;
		}
		if (!TypeTypes.PositiveType.IsNullOrEmpty() && TypeTypes.PositiveType.Get()->As<FSlotType>() != nullptr)
		{
			// TODO: an annotation whose types are flow types (MaybeFunctionTypes)
			return false;
		}
		BoundType = TypeTypes.PositiveType;
	}

	// An annotation that reported an error leaves the binding to take its payload's type, so it adds no further errors
	bool bAnnotationError = false;
	for (int32 Index = NumGlitches; Index < Analysis.Glitches.Glitches.Num(); ++Index)
	{
		bAnnotationError |= VerseLegacy::GetDiagnosticInfo(static_cast<VerseLegacy::EDiagnostic>(Analysis.Glitches.Glitches[Index].Id)).Severity == VerseLegacy::EDiagnosticSeverity::Error;
	}
	if (BoundType.IsNullOrEmpty() || IsUnknownType(Analysis, BoundType) || bAnnotationError)
	{
		// A binding with no annotation, `X := 5`, or with one of the unknown type has the type of what it binds. The legacy
		// analyzer gives it that type where it resolves the pattern (LSA:17655, 17886-17896), after the result of the arm
		// is analyzed with a binding of the unknown type: here the result sees the type the binding has in the end. So it
		// does of an annotation of the unknown type that reports nothing here, as a type alias of an error. After an error
		// of the annotation the result sees the unknown type, and reports nothing of the binding.
		SubExpr.bHasPayloadType = true;
		SubExpr.bAnnotationError = bAnnotationError;
		BoundType = bAnnotationError || SlotType.IsNullOrEmpty() ? Context.Execute(GlobalTypeQuery, ETypeKind::Unknown) : SlotType;
	}
	Tree.SetLocalType(Local, TQueryHandle<FType>(), BoundType);

	// As Extract, mapped as the argument, and InitDef, which has no mapping: the binding is the payload
	const VerseInc::SAstNodeId ArgSource = GetSourceId(Analysis, Arg);
	const int32 Extract = AddUnionPayload(Analysis, ArgSource, IsMapped(Arg), ValueVar, ValueType, BoundType);
	SubExpr.Binding = Binding;
	SubExpr.BindingType = BoundType;
	SubExpr.BindingNode = Tree.AddDataDefinition(ArgSource, false, BoundType, FAnalyzedDataDefinition{Binding, -1, AnnotationNode, Extract});
	return true;
}

bool DeclareVariantArmBindings(FExpressionAnalysis& Analysis, const VerseInc::CExprFunctionLiteral& Callback, const TQueryHandle<FDefinition>& ValueVar, const TQueryHandle<FType>& ValueType,
	const FCaseUnion& Union, FVariantArm& Arm)
{
	const VerseInc::CExprInvocation& CallDomain = static_cast<const VerseInc::CExprInvocation&>(*Callback.Domain());
	if (Arm.Scope == -1)
	{
		// TODO: an arm the collection made no scope of
		return false;
	}
	TGuardValue<int32> ArmScopeGuard(Analysis.CurrentScope, Arm.Scope);

	// Walk args, declare a binding for each Definition (typed-binding pattern)
	bool bHasDefinitionArg = false;
	const TArray<const VerseInc::CExpressionBase*> Args = GetPatternArguments(CallDomain);
	for (int32 ArgIndex = 0; ArgIndex < Args.Num(); ++ArgIndex)
	{
		const VerseInc::CExpressionBase* Arg = Args[ArgIndex];
		FCasePayloadSubExpr SubExpr;
		SubExpr.Argument = Arg;
		SubExpr.bIsBinding = Arg->GetNodeType() == VerseInc::EAstNodeType::Definition;
		bHasDefinitionArg |= SubExpr.bIsBinding;
		TQueryHandle<FType> SlotType;
		if (SubExpr.bIsBinding && !GetPatternSlotType(Analysis, Union, CallDomain, ArgIndex, Args.Num(), SlotType))
		{
			return false;
		}
		if (!DeclareBindingFromArg(Analysis, *Arg, ValueVar, ValueType, SlotType, SubExpr))
		{
			return false;
		}
		SubExpr.ValueExpr = SubExpr.bIsBinding ? static_cast<const VerseInc::CExprDefinition&>(*Arg).Value().Get() : Arg;
		Arm.SubExprs.Add(SubExpr);
	}

	if (bHasDefinitionArg)
	{
		// As Callback->SetDomain(CallDomain.TakeCallee()): the pattern is what is called
		Arm.Domain = CallDomain.GetCallee().Get();
	}
	return true;
}

TQueryHandle<FDefinition> GetPatternVariant(const FAnalyzedExpression& Tree, int32 CaseDomain)
{
	const VerseInc::EAstNodeType Type = Tree.Nodes[CaseDomain].GetNodeType();
	if (Type == VerseInc::EAstNodeType::Literal_UnionVariant)
	{
		return Tree.GetIdentifier(CaseDomain).Definition;
	}
	if (Type == VerseInc::EAstNodeType::Invoke_MakeUnion)
	{
		// As CExprMakeUnion::_Variant: that of its tag
		return Tree.GetIdentifier(Tree.GetChildren(CaseDomain)[0]).Definition;
	}
	return TQueryHandle<FDefinition>();
}

void RefineVariantResultType(FExpressionAnalysis& Analysis, int32 CaseDomain)
{
	Analysis.Tree.SetResultType(CaseDomain, GetVariantUnionType(Analysis, CaseDomain));
}

// As SPayloadKeyVisitor::VisitNode (LSA:17761-17778) of a node of the tree: its class, what its class adds that is a string,
// a number or a flag, and the same of the nodes under it. What a node means, a definition, is no part of it, nor are its
// types. False if not handled.
// The mapping type of a node, which the legacy key has, is left out: the tree does not say it.
static bool AppendPayloadKey(const FAnalyzedExpression& Tree, int32 Index, uLang::CUTF8StringBuilder& Key)
{
	const VerseInc::EAstNodeType Type = Tree.Nodes[Index].GetNodeType();
	Key.AppendFormat("(%s", VerseInc::GetAstNodeTypeInfo(Type)._CppClassName);
	if (Type == VerseInc::EAstNodeType::Literal_Number)
	{
		const FAnalyzedNumber& Number = Tree.GetNumber(Index);
		if (Number.bFloat)
		{
			Key.AppendFormat(" %a", Number.FloatValue);
		}
		else
		{
			Key.AppendFormat(" %lld", static_cast<long long>(Number.IntValue));
		}
	}
	else if (Type == VerseInc::EAstNodeType::Literal_Char)
	{
		Key.AppendFormat(" %u", Tree.GetCodePoint(Index));
	}
	else if (Type == VerseInc::EAstNodeType::Literal_String)
	{
		Key.Append(" \"");
		Key.Append(Tree.GetString(Index));
		Key.Append('\"');
	}
	else if (Type == VerseInc::EAstNodeType::Literal_Logic)
	{
		Key.AppendFormat(" %d", Tree.GetLogic(Index).Value ? 1 : 0);
	}
	else if (Type == VerseInc::EAstNodeType::Literal_Enum || Type == VerseInc::EAstNodeType::Literal_UnionVariant)
	{
		// As CEnumerator::AsCode and CUnionVariant::AsCode
		const FDefinition& Definition = *Tree.GetIdentifier(Index).Definition.Get();
		Key.AppendFormat(" %s.%s", Definition.Scope.Get()->Type.Get()->Name.AsCString(), Definition.Name.AsCString());
	}
	else if (Type == VerseInc::EAstNodeType::Invoke_BinaryArithmetic || Type == VerseInc::EAstNodeType::Invoke_Comparison)
	{
		Key.AppendFormat(" %d", static_cast<int32>(Tree.GetInvocation(Index).Op));
	}
	else if (Type == VerseInc::EAstNodeType::Invoke_Invocation || Type == VerseInc::EAstNodeType::Invoke_UnaryArithmetic || Type == VerseInc::EAstNodeType::Invoke_QueryValue)
	{
		Key.AppendFormat(" %d", static_cast<int32>(Tree.GetInvocation(Index).CallsiteBracketStyle));
	}
	else if (Type == VerseInc::EAstNodeType::Identifier_Function)
	{
		Key.AppendFormat(" %d", Tree.GetIdentifier(Index).bSuperQualified ? 1 : 0);
	}
	else if (Type == VerseInc::EAstNodeType::Invoke_Type)
	{
		Key.AppendFormat(" %d", Tree.GetInvokeType(Index).bIsFallible ? 1 : 0);
	}
	else if (Type == VerseInc::EAstNodeType::Invoke_TupleElement)
	{
		Key.AppendFormat(" %lld", static_cast<long long>(Tree.GetTupleElement(Index).ElemIdx));
	}
	else if (Type == VerseInc::EAstNodeType::Assignment)
	{
		Key.AppendFormat(" %d", static_cast<int32>(Tree.GetAssignment(Index).Op));
	}
	else if (Type == VerseInc::EAstNodeType::Flow_If)
	{
		// As CExprIf::_bIsFilter, which no analysis sets
		Key.Append(" 0");
	}
	else if (Type == VerseInc::EAstNodeType::Invoke_MakeNamed)
	{
		const VerseInc::CExpressionBase* Source = Tree.GetSource(Index);
		if (Source == nullptr || Source->GetNodeType() != VerseInc::EAstNodeType::Invoke_MakeNamed)
		{
			// TODO: a named value that is not written
			return false;
		}
		Key.Append(" \"");
		Key.Append(static_cast<const VerseInc::CExprMakeNamed&>(*Source).GetName().GetText());
		Key.Append('\"');
	}
	else if (Type == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		const VerseInc::CExpressionBase* Source = Tree.GetSource(Index);
		if (Source == nullptr || Source->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// TODO: a name that is not written
			return false;
		}
		Key.Append(" \"");
		Key.Append(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Source)._Symbol.GetText());
		Key.Append('\"');
	}
	else if (Type == VerseInc::EAstNodeType::Literal_Path || Type == VerseInc::EAstNodeType::Identifier_BuiltInMacro
		|| Type == VerseInc::EAstNodeType::MacroCall || Type == VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation || Type == VerseInc::EAstNodeType::Definition_ScopedAccessLevel
		|| Type == VerseInc::EAstNodeType::Definition_Module || Type == VerseInc::EAstNodeType::Ir_AllOne)
	{
		// TODO: the path, the symbol, the clauses, the access level or the name the class adds
		return false;
	}
	// A node of any other class adds nothing that is a string, a number or a flag

	for (const int32 Child : Tree.GetChildren(Index))
	{
		if (!AppendPayloadKey(Tree, Child, Key))
		{
			return false;
		}
	}
	Key.Append(')');
	return true;
}

bool ResolveVariantArmPayloads(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& PatternVariant, int32 CaseDomain, const VerseInc::CExprFunctionLiteral& Callback,
	const FExprCtx& ExprCtx, const TQueryHandle<FDefinition>& ValueVar, const TQueryHandle<FType>& ValueType, FVariantArm& Arm, FCaseUnion& Union)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	// As _PayloadField, which every variant has: of the variant of the value's union. The variant is one a use of it gave a type.
	const FUnionType& ValueUnion = *Union.Type.Get()->As<FUnionType>();
	TQueryHandle<FType> PayloadType;
	{
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		if (!GetVariantPayloadType(Relation, ValueUnion, PatternVariant, PayloadType))
		{
			return false;
		}
	}

	// As CUnion::AsCode and CUnionVariant::AsCode
	const uLang::CUTF8String UnionCode = AsCode(Context, ValueUnion);
	const uLang::CUTF8String VariantCode("%s.%s", UnionCode.AsCString(), PatternVariant.Get()->Name.AsCString());

	// AssertConstrain of the payload's type to `true` changes nothing: it is a type that is written
	bool bTrueVariant = false;
	{
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		const ESubtype PayloadIsTrue = IsSubtype(Relation, PayloadType, Context.Execute(GlobalTypeQuery, ETypeKind::True));
		if (PayloadIsTrue == ESubtype::NotHandled)
		{
			return false;
		}
		bTrueVariant = PayloadIsTrue == ESubtype::Yes;
	}

	if (Tree.Nodes[CaseDomain].GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeUnion && !bTrueVariant)
	{
		uLang::CUTF8StringBuilder KeyBuilder;
		if (!AppendPayloadKey(Tree, Tree.GetChildren(CaseDomain)[1], KeyBuilder))
		{
			return false;
		}
		const uLang::CUTF8String PayloadVariantString("%s|%s", VariantCode.AsCString(), KeyBuilder.AsCString());

		if (Union.KnownBindingPayloadVariants.Contains(VariantCode))
		{
			ReportGlitch(Analysis.Glitches, Callback, VerseLegacy::EDiagnostic::ErrSemantic_UnreachableCases,
				uLang::CUTF8String("Cannot reach case for union variant \"%s\"", VariantCode.AsCString()));
		}
		else if (!Union.KnownVariantPayloads.Contains(PayloadVariantString))
		{
			Union.KnownVariantPayloads.Add(PayloadVariantString);
		}
		else if (!HasIgnoreUnreachableAttributeHack(Context, Callback))
		{
			ReportGlitch(Analysis.Glitches, Callback, VerseLegacy::EDiagnostic::ErrSemantic_UnreachableCases,
				uLang::CUTF8String("Duplicate payload case for union variant \"%s\"", VariantCode.AsCString()));
		}
		return true;
	}

	if (bTrueVariant)
	{
		for (FCasePayloadSubExpr& PayloadSubExpr : Arm.SubExprs)
		{
			ReportGlitch(Analysis.Glitches, Callback, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
				uLang::CUTF8String("Variant `%s.%s` has no payload to bind.", UnionCode.AsCString(), VariantCode.AsCString()));
			PayloadSubExpr.ValueExpr = nullptr;
		}
	}
	else
	{
		const TQueryHandle<FType> PayloadNormalType = GetNormalType(Analysis, PayloadType);
		const FTupleType* TupleType = PayloadNormalType.Get()->As<FTupleType>();
		const FTupleType* ExpectedTuple = TupleType != nullptr && Arm.SubExprs.Num() > 1 && Arm.SubExprs.Num() == TupleType->Elements.Num() ? TupleType : nullptr;

		FTypeList PatternElementTypes;
		for (int32 SubExprIndex = 0; SubExprIndex < Arm.SubExprs.Num(); ++SubExprIndex)
		{
			// The type of a value that is an error is unknown, as that of an argument with no value
			FCasePayloadSubExpr& PayloadSubExpr = Arm.SubExprs[SubExprIndex];
			TQueryHandle<FType> ElementType;
			if (PayloadSubExpr.ValueExpr != nullptr)
			{
				if (!AnalyzeExpression(Analysis, *PayloadSubExpr.ValueExpr, ExprCtx, PayloadSubExpr.ValueNode))
				{
					return false;
				}
				ElementType = Tree.Nodes[PayloadSubExpr.ValueNode].ResultType;
			}
			if (ElementType.IsNullOrEmpty() || IsUnknownType(Analysis, ElementType))
			{
				ElementType = ExpectedTuple != nullptr ? ExpectedTuple->Elements[SubExprIndex] : PayloadType;
			}
			PatternElementTypes.Types.Add(ElementType);
		}
		const int32 NumPatternElements = PatternElementTypes.Types.Num();
		const TQueryHandle<FType> PatternPayloadType = NumPatternElements == 1
			? PatternElementTypes.Types[0]
			: TQueryHandle<FType>(Context.Execute(TupleTypeQuery, MoveTemp(PatternElementTypes), NumPatternElements));

		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		const ESubtype PatternIsPayload = IsSubtype(Relation, PatternPayloadType, PayloadType);
		if (PatternIsPayload == ESubtype::NotHandled)
		{
			return false;
		}
		if (PatternIsPayload == ESubtype::No)
		{
			const TQueryHandle<FType> PrintedPayloadType = GetPrintedType(Analysis, PayloadType);
			const TQueryHandle<FType> PrintedPatternType = GetPrintedType(Analysis, PatternPayloadType);
			if (PrintedPayloadType.IsNullOrEmpty() || PrintedPatternType.IsNullOrEmpty())
			{
				// TODO: the code of a type that is not handled (IsCodeNotHandled)
				return false;
			}
			ReportGlitch(Analysis.Glitches, Callback, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
				uLang::CUTF8String("The pattern for variant `%s.%s` expects a payload of type %s, but matches %s.", UnionCode.AsCString(), VariantCode.AsCString(),
					AsCode(Context, *PrintedPayloadType.Get()).AsCString(), AsCode(Context, *PrintedPatternType.Get()).AsCString()));
		}
		else
		{
			for (int32 SubExprIndex = 0; SubExprIndex < Arm.SubExprs.Num(); ++SubExprIndex)
			{
				const TQueryHandle<FType>& BindingType = Arm.SubExprs[SubExprIndex].BindingType;
				if (!Arm.SubExprs[SubExprIndex].bIsBinding || BindingType.IsNullOrEmpty() || Arm.SubExprs[SubExprIndex].bHasPayloadType)
				{
					continue;
				}
				const TQueryHandle<FType>& SlotType = ExpectedTuple != nullptr ? ExpectedTuple->Elements[SubExprIndex] : PayloadType;
				const ESubtype SlotIsBinding = IsSubtype(Relation, SlotType, BindingType);
				if (SlotIsBinding == ESubtype::NotHandled)
				{
					return false;
				}
				if (SlotIsBinding == ESubtype::No)
				{
					const TQueryHandle<FType> PrintedBindingType = GetPrintedType(Analysis, BindingType);
					const TQueryHandle<FType> PrintedSlotType = GetPrintedType(Analysis, SlotType);
					if (PrintedBindingType.IsNullOrEmpty() || PrintedSlotType.IsNullOrEmpty())
					{
						// TODO: the code of a type that is not handled (IsCodeNotHandled)
						return false;
					}
					ReportGlitch(Analysis.Glitches, Callback, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
						uLang::CUTF8String("The binding for variant `%s.%s` has type %s, which doesn't accept its payload of type %s.", UnionCode.AsCString(), VariantCode.AsCString(),
							AsCode(Context, *PrintedBindingType.Get()).AsCString(), AsCode(Context, *PrintedSlotType.Get()).AsCString()));
				}
			}
		}

		// A binding of one of several arguments is the element of the payload, a tuple. One whose type is unknown, its
		// annotation an error, takes the type of what it binds, as one with no annotation.
		for (int32 SubExprIndex = 0; SubExprIndex < Arm.SubExprs.Num(); ++SubExprIndex)
		{
			FCasePayloadSubExpr& PayloadSubExpr = Arm.SubExprs[SubExprIndex];
			if (PayloadSubExpr.BindingNode == -1)
			{
				continue;
			}
			const bool bDestructured = TupleType != nullptr && Arm.SubExprs.Num() > 1 && SubExprIndex < TupleType->Elements.Num();
			const bool bUnknown = PayloadSubExpr.bHasPayloadType;
			if (!bDestructured && !bUnknown)
			{
				continue;
			}
			if (bUnknown && IsUnknownType(Analysis, PayloadSubExpr.BindingType) && !PayloadSubExpr.bAnnotationError)
			{
				// TODO: a binding with no type of its own in a pattern that names the union by another name than its own, as
				// an alias: the result of the arm is analyzed with a binding of the unknown type
				return false;
			}
			const TQueryHandle<FType> SlotType = bDestructured ? TupleType->Elements[SubExprIndex] : PayloadType;
			const VerseInc::SAstNodeId ArgSource = GetSourceId(Analysis, *PayloadSubExpr.Argument);
			int32 BindingValue = AddUnionPayload(Analysis, ArgSource, false, ValueVar, ValueType, bDestructured ? PayloadType : SlotType);
			if (bDestructured)
			{
				const int32 PayloadRead = BindingValue;
				BindingValue = Tree.AddTupleElement(ArgSource, false, SlotType, FAnalyzedTupleElement{SubExprIndex}, MakeArrayView(&PayloadRead, 1));
			}
			if (bUnknown)
			{
				Tree.SetLocalType(Tree.FindLocal(PayloadSubExpr.Binding), TQueryHandle<FType>(), SlotType);
				PayloadSubExpr.BindingType = SlotType;
			}
			const int32 AnnotationNode = Tree.GetDataDefinition(PayloadSubExpr.BindingNode).ValueDomain;
			PayloadSubExpr.BindingNode = Tree.AddDataDefinition(ArgSource, false, PayloadSubExpr.BindingType, FAnalyzedDataDefinition{PayloadSubExpr.Binding, -1, AnnotationNode, BindingValue});
		}
	}

	if (!Arm.HasValueSubExpr())
	{
		Union.KnownBindingPayloadVariants.AddUnique(VariantCode);
		if (Union.RemainingVariants.RemoveSingle(PatternVariant) == 0 && !HasIgnoreUnreachableAttributeHack(Context, Callback))
		{
			ReportGlitch(Analysis.Glitches, Callback, VerseLegacy::EDiagnostic::ErrSemantic_UnreachableCases, "Duplicate (and unreachable) union variant case");
		}
	}
	return true;
}

void AddVariantTagOperands(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& PatternVariant, const VerseInc::SAstNodeId& ArmSource, int32& ValueUse, int32& OutCaseDomain)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const TQueryHandle<FType> TagType = Tree.Nodes[ValueUse].ResultType;
	const int32 Subject = ValueUse;
	ValueUse = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_UnionTag, ArmSource, false, TagType, MakeArrayView(&Subject, 1));
	FAnalyzedIdentifier Variant;
	Variant.Definition = PatternVariant;
	OutCaseDomain = Tree.AddIdentifier(VerseInc::EAstNodeType::Literal_UnionVariant, ArmSource, false, TagType, Variant);
}

bool EmitVariantArmValueMatches(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& PatternVariant, const FVariantArm& Arm, const VerseInc::CExprFunctionLiteral& Callback,
	const TQueryHandle<FDefinition>& ValueVar, const TQueryHandle<FType>& ValueType, bool bIsLast, TArray<int32>& OutComparisons)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	// Emits the per-element value comparisons for mixed payloads such as my_union.StringNumber(String : string, 4).
	// Full-value payloads (my_union.StringNumber("Hello", 4)) are compared whole, and all-binding payloads are resolved in
	// ResolveVariantArmPayloads.
	TQueryHandle<FType> MatchPayloadType;
	{
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		if (!GetVariantPayloadType(Relation, *GetNormalType(Analysis, ValueType).Get()->As<FUnionType>(), PatternVariant, MatchPayloadType))
		{
			return false;
		}
	}
	const TQueryHandle<FType> MatchPayloadNormalType = GetNormalType(Analysis, MatchPayloadType);
	const FTupleType* MatchPayloadTuple = MatchPayloadNormalType.Get()->As<FTupleType>();
	const TQueryHandle<FDefinition> EqOp = FindComparableEqualOp(*Context.Execute(BuiltInTableQuery).Get());
	const VerseInc::SAstNodeId ArmSource = GetSourceId(Analysis, Callback);
	for (int32 SubExprIndex = 0; SubExprIndex < Arm.SubExprs.Num(); ++SubExprIndex)
	{
		const FCasePayloadSubExpr& PayloadSubExpr = Arm.SubExprs[SubExprIndex];
		if (PayloadSubExpr.ValueExpr == nullptr)
		{
			continue;
		}
		if (PayloadSubExpr.ValueNode == -1)
		{
			// TODO: a value ResolveVariantArmPayloads did not analyze, which is analyzed here, in the scope of the condition
			// (LSA:17950-17953): no arm that comes here has one
			return false;
		}

		// The element is mapped as the value it is compared with
		int32 PayloadElement = AddUnionPayload(Analysis, ArmSource, false, ValueVar, ValueType, MatchPayloadType);
		if (MatchPayloadTuple != nullptr && SubExprIndex < MatchPayloadTuple->Elements.Num())
		{
			const int32 PayloadRead = PayloadElement;
			const FAnalyzedNode ValueNode = Tree.Nodes[PayloadSubExpr.ValueNode];
			PayloadElement = Tree.AddTupleElement(ValueNode.Source, ValueNode.bMapped, MatchPayloadTuple->Elements[SubExprIndex], FAnalyzedTupleElement{SubExprIndex}, MakeArrayView(&PayloadRead, 1));
			if (const SVstNodeRef* VstNode = Tree.FindVstNode(PayloadSubExpr.ValueNode))
			{
				const SVstNodeRef VstNodeCopy = *VstNode;
				Tree.SetMappedVstNode(PayloadElement, VstNodeCopy);
			}
		}

		TQueryHandle<FFunctionType> ComparisonType;
		TArray<FInstantiatedTypeVariable> InstantiatedTypeVariables;
		if (!InstantiateFunction(Analysis, EqOp, -1, ComparisonType, InstantiatedTypeVariables))
		{
			return false;
		}
		const FTupleType* ParamTypes = GetNormalType(Analysis, ComparisonType.Get()->ParamsType).Get()->As<FTupleType>();
		checkf(ParamTypes != nullptr && ParamTypes->Elements.Num() == 2, TEXT("EqOp should take two parameters"));
		const TQueryHandle<FType> ElementExpectedType = ParamTypes->Elements[0];
		int32 PatternValue = PayloadSubExpr.ValueNode;
		const TQueryHandle<FType> PayloadElementType = Tree.Nodes[PayloadElement].ResultType;
		const TQueryHandle<FType> PatternValueType = Tree.Nodes[PatternValue].ResultType;
		if (!ApplyTypeToExpression(Analysis, ElementExpectedType, PayloadElementType, PayloadElement, VerseLegacy::EDiagnostic::ErrSemantic_CaseTypeMismatch, "This case expects", "the case value",
				PayloadElement)
			|| !ApplyTypeToExpression(Analysis, ElementExpectedType, PatternValueType, PatternValue, VerseLegacy::EDiagnostic::ErrSemantic_CaseTypeMismatch, "This case expects",
				"the case pattern value", PatternValue))
		{
			return false;
		}
		OutComparisons.Add(AddCaseComparison(Analysis, ArmSource, bIsLast, ComparisonType, PayloadElement, PatternValue));
	}
	return true;
}

int32 WrapPayloadWithBindingInits(FExpressionAnalysis& Analysis, const FVariantArm& Arm, const VerseInc::SAstNodeId& ArmSource, int32 Body)
{
	if (!Arm.HasBinding())
	{
		return Body;
	}

	// As BindingBlock, of the scope of the arm: it has no mapping. As CExprCodeBlock::GetResultType: the type of the body.
	TArray<int32, TInlineAllocator<4>> Statements;
	for (const FCasePayloadSubExpr& PayloadSubExpr : Arm.SubExprs)
	{
		if (PayloadSubExpr.BindingNode != -1)
		{
			Statements.Add(PayloadSubExpr.BindingNode);
		}
	}
	Statements.Add(Body);
	return Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, ArmSource, false, Analysis.Tree.Nodes[Body].ResultType, Statements);
}
