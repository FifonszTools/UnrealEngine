// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/CaseAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UnionAnalysis.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The words AnalyzeMacroCall_Case takes by name
struct FCaseWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _InnateMacros._case
	FOffsetString CaseMacro;

	// As _IntrinsicSymbols._Wildcard: `_`
	FOffsetString Wildcard;
};
NESS_REFLECT_STRUCT(, FCaseWords, void, CaseMacro, Wildcard);

void AddCaseAnalysis(FQueryRegistration& Registration)
{
	FCaseWords Words;
	Words.CaseMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Case));
	Words.Wildcard = "_";
	Registration.AddData(MoveTemp(Words));
}

const FOffsetString& GetCaseMacroWord(IQueryContext& Context)
{
	return Context.GetQueryData<FCaseWords>()->CaseMacro;
}

// As IsWildcardCase (LSA:18076-18086), of the pattern of an arm, which is null of what is no `Pattern => Result`
static bool IsWildcardCase(const FCaseWords& Words, const VerseInc::CExpressionBase* Domain)
{
	return Domain != nullptr && Domain->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
		&& static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Domain)._Symbol.GetText() == Words.Wildcard.ToStringView();
}

bool HasIgnoreUnreachableAttributeHack(IQueryContext& Context, const VerseInc::CExpressionBase& Expression)
{
	if (!Expression.HasAttributes())
	{
		return false;
	}
	const uLang::CUTF8String& ClassName = FindIgnoreUnreachableClass(*Context.Execute(BuiltInTableQuery).Get()).Get()->BuiltIn.Get()->Name;
	return Expression._Attributes.ContainsByPredicate([&ClassName](const VerseInc::SAttribute& Attribute) { return IsAttributeHack(Attribute, ClassName); });
}

void CollectCaseLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 Scope, TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild)
{
	FAnalyzedExpression& Tree = Analysis.Tree;

	// As AnalyzeMacroCall_Case: an error where the form is not `case(..){..}` or either clause is empty
	VerseLegacy::EDiagnostic Glitch{};
	if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m2, VerseInc::EMacroClauseTag::None, Glitch) || MacroCall.Clauses()[0].Exprs().IsEmpty()
		|| MacroCall.Clauses()[1].Exprs().IsEmpty())
	{
		return;
	}

	// The scope of the `case`, with the data its value is kept in
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	const int32 CaseScope = Tree.AddScope(Scope, Source);
	Tree.AddLocal(Analysis.Context.Execute(DefinitionQuery, MakeAstNodeRef(Analysis.Owner, MacroCall), TLazyQueryHandle<FScope>(Analysis.Scope), EDefinitionSite::Local), CaseScope,
		GetPosition(Analysis, MacroCall));

	// The value is a code block (AnalyzeMacroClauseAsCodeBlock)
	const int32 ValueScope = Tree.AddScope(CaseScope, Source);
	for (const uLang::TSRef<VerseInc::CExpressionBase>& ValueExpr : MacroCall.Clauses()[0].Exprs())
	{
		CollectChild(*ValueExpr, ValueScope);
	}

	// An arm that is no `Pattern => Result` is not analyzed. An arm whose pattern is a call has a scope of its own, as the
	// arm of a variant of a union (DeclareVariantArmBindings, LSA:17712): what the value is is not known here.
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Arm : MacroCall.Clauses()[1].Exprs())
	{
		if (Arm->GetNodeType() == VerseInc::EAstNodeType::Literal_Function)
		{
			const VerseInc::CExprFunctionLiteral& Callback = static_cast<const VerseInc::CExprFunctionLiteral&>(*Arm);
			if (Callback.Domain()->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
			{
				CollectVariantArmLocals(Analysis, Callback, CaseScope, CollectChild);
				continue;
			}
			CollectChild(*Callback.Range(), CaseScope);
			CollectChild(*Callback.Domain(), CaseScope);
		}
	}
}

// As ReplaceNodeWithError(MacroCallAst): the error has the macro call, whose name is no node of the tree
static int32 AddCaseError(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall)
{
	const int32 MacroCallNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::MacroCall, GetSourceId(Analysis, MacroCall), true, TQueryHandle<FType>());
	return Analysis.Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), MacroCallNode);
}

// An `if` of the chain the arms are made into, whose `else` the arms after it fill
struct FCaseIf
{
	// The arm, which the `if` is mapped as
	VerseInc::SAstNodeId Source;

	// Nodes of the tree
	int32 Condition = -1;
	int32 ThenClause = -1;
};

// As ResultAst while the arms are analyzed, past the definition of the value: the chain of `if`, the first of which is a
// statement of the block, and what FillDanglingElse fills the last `else` with
struct FCaseChain
{
	TArray<FCaseIf> Ifs;

	// A node of the tree, -1 while the `else` dangles
	int32 Else = -1;

	// As LubType: what each `if` is of
	TQueryHandle<FType> LubType;
};

// The chain as a node of the tree, the last `if` first. -1 of a chain with nothing in it.
static int32 AddCaseChain(FAnalyzedExpression& Tree, const FCaseChain& Chain)
{
	int32 Node = Chain.Else;
	for (int32 Index = Chain.Ifs.Num() - 1; Index >= 0; --Index)
	{
		// As ReplaceMapping(*Callback, CaseIf): mapped as its arm
		const FCaseIf& If = Chain.Ifs[Index];
		Node = Tree.AddIf(If.Source, true, Chain.LubType, FAnalyzedIf{If.Condition, If.ThenClause, Node});
	}
	return Node;
}

// As SemanticTypeUtils::IsStringType
static bool IsStringType(FExpressionAnalysis& Analysis, const FType& NormalType)
{
	const FArrayType* ArrayType = NormalType.As<FArrayType>();
	return ArrayType != nullptr && GetNormalType(Analysis, ArrayType->InnerType).Get()->Kind == ETypeKind::Char8;
}

int32 AddCaseComparison(FExpressionAnalysis& Analysis, const VerseInc::SAstNodeId& ArmSource, bool bIsLast, const TQueryHandle<FFunctionType>& FunctionType, int32 Value, int32 Pattern)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();

	// The argument: an operand that is an error has the unknown type
	const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	const TQueryHandle<FType>& ValueType = Tree.Nodes[Value].ResultType;
	const TQueryHandle<FType>& PatternType = Tree.Nodes[Pattern].ResultType;
	FTypeList ArgumentTypes;
	ArgumentTypes.Types = {ValueType.IsNullOrEmpty() ? UnknownType : ValueType, PatternType.IsNullOrEmpty() ? UnknownType : PatternType};
	const int32 ArgumentElements[2] = {Value, Pattern};
	const int32 Argument = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, ArmSource, false, TQueryHandle<FType>(Context.Execute(TupleTypeQuery, MoveTemp(ArgumentTypes), 2)),
		MakeArrayView(ArgumentElements));

	// The callee is the function itself, with the type of its signature, and the call is through FunctionType
	const TQueryHandle<FDefinition> CaseComparisonFunction = bIsLast ? FindComparableNotEqualOp(Table) : FindComparableEqualOp(Table);
	FAnalyzedIdentifier CalleeIdentifier;
	CalleeIdentifier.Definition = CaseComparisonFunction;
	FAnalyzedInvocation CaseComparison;
	CaseComparison.CallsiteBracketStyle = static_cast<uint8>(VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets);
	CaseComparison.Op = static_cast<uint8>(bIsLast ? VerseInc::CExprComparison::EOp::noteq : VerseInc::CExprComparison::EOp::eq);
	CaseComparison.ResolvedCalleeType = FunctionType;
	CaseComparison.Callee = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Function, ArmSource, false,
		TQueryHandle<FType>(CaseComparisonFunction.Get()->BuiltIn.Get()->Signature.FunctionType), CalleeIdentifier);
	CaseComparison.Argument = Argument;
	return Tree.AddInvocation(VerseInc::EAstNodeType::Invoke_Comparison, ArmSource, false, FunctionType.Get()->ReturnType, CaseComparison);
}

// As AssertConstrain(Type, &Type->GetNormalType()), which changes nothing but a flow type of the analysis. False if not handled.
static bool ConstrainToNormalType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type, const TQueryHandle<FType>& NormalType)
{
	if (!MentionsSlotType(Type))
	{
		return true;
	}
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	return Constrain(Relation, Type, NormalType) == ESubtype::Yes;
}

bool AnalyzeMacroCall_Case(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const FCaseWords& Words = *Context.GetQueryData<FCaseWords>();

	if (Analysis.bFormsNotImplemented)
	{
		// As LSA:17985-17989, of a `case` in a type of a declaration and in the body of a function with no return type: no
		// local under it is made
		if (!SetLocalsNotMade(Analysis, MacroCall))
		{
			return false;
		}
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Support for 'case' in this context is not yet implemented.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	// Verify that macro is of the form 'case(){}' or 'case() in {}'
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m2))
	{
		OutNode = AddCaseError(Analysis, MacroCall);
		return true;
	}
	const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Patterns = MacroCall.Clauses()[1].Exprs();
	if (Patterns.IsEmpty())
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NoCasePatterns);
		OutNode = AddCaseError(Analysis, MacroCall);
		return true;
	}

	// The arms become a chain of `if`, each of the value compared with its pattern:
	//
	//     tmp = e
	//     if (tmp = a):
	//         x
	//     else:
	//         if (tmp = b):
	//             y
	//         else:
	//             z
	if (MacroCall.Clauses()[0].Exprs().IsEmpty())
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_EmptyValueClause);
		OutNode = AddCaseError(Analysis, MacroCall);
		return true;
	}

	// As _AssociatedScope of ResultAst: the scope the collection made of the `case`
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	int32 CaseScope = -1;
	if (!EnterControlScope(Analysis, Source, CaseScope))
	{
		return false;
	}
	TGuardValue<int32> OuterScopeGuard(Analysis.CurrentScope, CaseScope);

	// As ValueVar, a definition with no name, whose value is the first clause as a code block. A value that is an error has
	// the unknown type.
	const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	const TQueryHandle<FDefinition> ValueVar = Context.Execute(DefinitionQuery, MakeAstNodeRef(Analysis.Owner, MacroCall), TLazyQueryHandle<FScope>(Analysis.Scope), EDefinitionSite::Local);
	int32 ValueValue = -1;
	if (!AnalyzeMacroClauseAsCodeBlock(Analysis, MacroCall, ExprCtx, ValueValue))
	{
		return false;
	}
	const TQueryHandle<FType> ValueType = Tree.Nodes[ValueValue].ResultType;
	Tree.SetLocalType(Tree.FindLocal(ValueVar), TQueryHandle<FType>(), ValueType);
	const int32 ValueDefinition = Tree.AddDataDefinition(Source, false, ValueType, FAnalyzedDataDefinition{ValueVar, -1, -1, ValueValue});

	const TQueryHandle<FType> ValueNormalType = GetNormalType(Analysis, ValueType.IsNullOrEmpty() ? UnknownType : ValueType);
	TArray<TQueryHandle<FDefinition>> RemainingEnumerators;
	bool bEnumeratorIsOpen = false;
	uLang::CUTF8String EnumerationName;
	if (ValueNormalType.Get()->Kind == ETypeKind::Enumeration)
	{
		const TQueryHandle<FDefinition>& Enumeration = static_cast<const FDefinitionType&>(*ValueNormalType.Get()).Definition.Declaration;
		if (Enumeration.IsNullOrEmpty())
		{
			// TODO: an enumeration that is no definition of the source
			return false;
		}
		const FEnumSpecifiers& Specifiers = *Context.Execute(EnumSpecifiersQuery, Analysis.Project, Enumeration).Get();
		if (!Specifiers.bEnumeration || Specifiers.Openness == EEnumOpenness::NotHandled)
		{
			// TODO: an enumeration whose specifiers are not handled (EnumSpecifiersQuery)
			return false;
		}
		bEnumeratorIsOpen = Specifiers.Openness == EEnumOpenness::Open;
		EnumerationName = Enumeration.Get()->Name;
		for (const FTypeMember& Enumerator : Context.Execute(TypeMembersQuery, Enumeration).Get()->Members)
		{
			RemainingEnumerators.Add(Enumerator.Definition);
		}
	}
	// As UnionValueType, RemainingVariants and bUnionIsOpen
	FCaseUnion Union;
	if (ValueNormalType.Get()->Kind == ETypeKind::Union && !GetCaseUnion(Analysis, ValueNormalType, Union))
	{
		return false;
	}

	// As ArmPayloadSubExprs and ArmBindingScopes, and DeclareVariantArmBindings of a `case` over a union (LSA:17689-17746)
	TArray<FVariantArm> Arms;
	Arms.SetNum(Patterns.Num());
	for (int32 Index = 0; Index < Patterns.Num(); ++Index)
	{
		// Skip missing => arm or literals as they are handled generically later on
		const VerseInc::CExpressionBase& Expression = *Patterns[Index];
		if (Expression.GetNodeType() != VerseInc::EAstNodeType::Literal_Function)
		{
			continue;
		}
		const VerseInc::CExprFunctionLiteral& Callback = static_cast<const VerseInc::CExprFunctionLiteral&>(Expression);
		FVariantArm& Arm = Arms[Index];
		Arm.Domain = Callback.Domain().Get();
		Arm.Scope = Tree.FindScope(CaseScope, GetSourceId(Analysis, Callback));
		if (Union.Union.IsNullOrEmpty())
		{
			// The scope is made by the form of the arm (CollectCaseLocals)
			DissolveVariantArmScope(Analysis, Arm);
			continue;
		}

		// Case arm must be an invocation (we allow my_union.Void() but not my_union.Void)
		if (Arm.Domain->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
		{
			if (!IsWildcardCase(Words, Arm.Domain))
			{
				ReportGlitch(Analysis.Glitches, Expression, VerseLegacy::EDiagnostic::ErrSemantic_BadCasePattern, "Expected union variant followed by parenthesis in 'case'");
			}
			continue;
		}
		if (!DeclareVariantArmBindings(Analysis, Callback, ValueVar, ValueType, Union, Arm))
		{
			return false;
		}
	}

	// Collect the least-upper-bound (LUB) type of all of the pattern ranges (i.e. the code that executes for the case
	// patterns) first: a single type that all of the `if` use
	FCaseChain Chain;
	TArray<int32> Ranges;
	Ranges.Init(-1, Patterns.Num());
	for (int32 Index = 0; Index < Patterns.Num(); ++Index)
	{
		const VerseInc::CExpressionBase& Expression = *Patterns[Index];
		if (Expression.GetNodeType() != VerseInc::EAstNodeType::Literal_Function)
		{
			ReportGlitch(Analysis.Glitches, Expression, VerseLegacy::EDiagnostic::ErrSemantic_BadCasePattern);
			continue;
		}

		// As ArmScopeGuard: the result of an arm with a scope is analyzed in it
		TGuardValue<int32> ArmScopeGuard(Analysis.CurrentScope, Arms[Index].Scope != -1 ? Arms[Index].Scope : Analysis.CurrentScope);
		if (!AnalyzeExpression(Analysis, *static_cast<const VerseInc::CExprFunctionLiteral&>(Expression).Range(), WithControlFlowResultReferenceableContext(ExprCtx), Ranges[Index]))
		{
			return false;
		}
		const TQueryHandle<FType> RangeType = Tree.Nodes[Ranges[Index]].ResultType.IsNullOrEmpty() ? UnknownType : Tree.Nodes[Ranges[Index]].ResultType;
		if (Chain.LubType.IsNullOrEmpty())
		{
			Chain.LubType = RangeType;
			continue;
		}
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		Chain.LubType = Join(Relation, Chain.LubType, RangeType);
		if (Chain.LubType.IsNullOrEmpty())
		{
			return false;
		}
	}

	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	for (int32 Index = 0; Index < Patterns.Num(); ++Index)
	{
		const VerseInc::CExpressionBase& Expression = *Patterns[Index];
		if (Expression.GetNodeType() != VerseInc::EAstNodeType::Literal_Function)
		{
			OutNode = AddCaseError(Analysis, MacroCall);
			return true;
		}
		const VerseInc::CExprFunctionLiteral& Callback = static_cast<const VerseInc::CExprFunctionLiteral&>(Expression);
		const VerseInc::SAstNodeId ArmSource = GetSourceId(Analysis, Callback);
		const int32 PatternRange = Ranges[Index];

		if (IsWildcardCase(Words, Arms[Index].Domain))
		{
			const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Arms[Index].Domain);
			if (Identifier.Qualifier())
			{
				ReportGlitch(Analysis.Glitches, Expression, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedQualifier,
					uLang::CUTF8String("You do not need to explicitly qualify the built-in wildcard (`%s`) identifier since there isn't any disambiguation.", Words.Wildcard.AsCString()));
			}
			// i.e. `A._`
			else if (Identifier.Context())
			{
				ReportGlitch(Analysis.Glitches, Expression, VerseLegacy::EDiagnostic::ErrSemantic_BadCasePattern,
					uLang::CUTF8String("Wildcard (`%s`) identifiers cannot have a prefix.", Words.Wildcard.AsCString()));
			}
			else
			{
				if (Index != Patterns.Num() - 1)
				{
					ReportGlitch(Analysis.Glitches, Expression, VerseLegacy::EDiagnostic::ErrSemantic_UnreachableCases,
						uLang::CUTF8String("The wildcard ('%s') case should come last in order to avoid unreachable cases", Words.Wildcard.AsCString()));
				}
				Chain.Else = PatternRange;
				break;
			}
		}

		// The pattern: of one with a binding what is called (DeclareVariantArmBindings)
		int32 CaseDomain = -1;
		if (!AnalyzeExpression(Analysis, *Arms[Index].Domain, ExprCtx, CaseDomain))
		{
			return false;
		}
		const VerseInc::EAstNodeType CaseDomainNodeType = Tree.Nodes[CaseDomain].GetNodeType();
		if (CaseDomainNodeType == VerseInc::EAstNodeType::Literal_UnionVariant)
		{
			RefineVariantResultType(Analysis, CaseDomain);
		}
		const TQueryHandle<FType> CaseType = Tree.Nodes[CaseDomain].ResultType;
		const TQueryHandle<FType> CaseNormalType = GetNormalType(Analysis, CaseType.IsNullOrEmpty() ? UnknownType : CaseType);
		const ETypeKind CaseKind = CaseNormalType.Get()->Kind;

		// Variant pattern, in either of: construction, or bare ref. A call of a variant is analyzed into one of them or
		// into an error (AnalyzeUnionVariantType).
		const bool bIsVariantConstructionPattern = CaseDomainNodeType == VerseInc::EAstNodeType::Invoke_MakeUnion || CaseDomainNodeType == VerseInc::EAstNodeType::Literal_UnionVariant;

		// We're currently opting in only certain literals
		TQueryHandle<FDefinition> PatternVariant;
		TQueryHandle<FType> PatternUnionType;
		bool bVariantArmMismatch = false;
		const bool bIsInvalidPattern = !bIsVariantConstructionPattern && CaseDomainNodeType != VerseInc::EAstNodeType::Literal_Logic
			&& CaseDomainNodeType != VerseInc::EAstNodeType::Literal_Number && CaseDomainNodeType != VerseInc::EAstNodeType::Literal_Char
			&& CaseDomainNodeType != VerseInc::EAstNodeType::Literal_String && CaseDomainNodeType != VerseInc::EAstNodeType::Literal_Enum;
		if (bIsVariantConstructionPattern)
		{
			PatternVariant = GetPatternVariant(Tree, CaseDomain);
			PatternUnionType = GetNormalType(Analysis, GetVariantUnionType(Analysis, CaseDomain));
			if (!Union.Union.IsNullOrEmpty() && PatternUnionType != Union.Type && PatternVariant.Get()->Scope.Get()->Type == Union.Union)
			{
				// "An arm naming a wider instantiation (e.g. `u(comparable)` over a `u(int)` value) matches by tag, so resolve
				// it against the scrutinee's union. A narrower arm would need a runtime test of the payload's type."
				FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
				const ESubtype ValueIsPattern = IsInstance(*PatternUnionType.Get()->As<FUnionType>()) ? IsSubtype(Relation, Union.Type, PatternUnionType) : ESubtype::Yes;
				if (ValueIsPattern == ESubtype::NotHandled)
				{
					return false;
				}
				if (ValueIsPattern == ESubtype::Yes)
				{
					PatternUnionType = Union.Type;
				}
				else
				{
					bVariantArmMismatch = true;
				}
			}
			if (!Union.Union.IsNullOrEmpty() && PatternUnionType == Union.Type
				&& !ResolveVariantArmPayloads(Analysis, PatternVariant, CaseDomain, Callback, ExprCtx, ValueVar, ValueType, Arms[Index], Union))
			{
				return false;
			}
		}
		const bool bVariantArmResolved = !PatternVariant.IsNullOrEmpty() && !Union.Union.IsNullOrEmpty() && PatternUnionType == Union.Type;
		const TQueryHandle<FType> PrintedCaseType = CaseType.IsNullOrEmpty() ? UnknownType : GetPrintedType(Analysis, CaseType);
		if (bIsInvalidPattern)
		{
			if (PrintedCaseType.IsNullOrEmpty())
			{
				// TODO: the code of a type that is not handled (IsCodeNotHandled)
				return false;
			}
			ReportGlitch(Analysis.Glitches, Callback, VerseLegacy::EDiagnostic::ErrSemantic_InvalidCasePattern,
				uLang::CUTF8String("The case pattern type: %s was not valid. Currently, only logic/number/char/string/enum literals and union variant constructions are supported.",
					AsCode(Context, *PrintedCaseType.Get()).AsCString()));
		}

		// Even if the case domain is an unresolved identifier, we still want to process its sub-expressions
		if (!IsUnknownType(Analysis, ValueType) && !IsUnknownType(Analysis, CaseType) && (bVariantArmMismatch || !bVariantArmResolved))
		{
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			const ESubtype CaseIsSubtype = bVariantArmMismatch ? ESubtype::No : IsSubtype(Relation, CaseType, ValueType);
			if (CaseIsSubtype == ESubtype::NotHandled)
			{
				return false;
			}
			if (CaseIsSubtype == ESubtype::No)
			{
				const TQueryHandle<FType> PrintedValueType = GetPrintedType(Analysis, ValueType);
				if (PrintedValueType.IsNullOrEmpty() || PrintedCaseType.IsNullOrEmpty())
				{
					// TODO: the code of a type that is not handled (IsCodeNotHandled)
					return false;
				}
				ReportGlitch(Analysis.Glitches, Callback, VerseLegacy::EDiagnostic::ErrSemantic_CaseTypeMismatch,
					uLang::CUTF8String("The case condition value has type `%s`, but this case has an incompatible type `%s`.", AsCode(Context, *PrintedValueType.Get()).AsCString(),
						AsCode(Context, *PrintedCaseType.Get()).AsCString()));

				// As ReplaceNodeWithError(ResultAst), which has the macro call after what it had: the block has no mapping
				TArray<int32, TInlineAllocator<3>> Statements;
				Statements.Add(ValueDefinition);
				if (const int32 ChainNode = AddCaseChain(Tree, Chain); ChainNode != -1)
				{
					Statements.Add(ChainNode);
				}
				Statements.Add(Tree.AddAnalyzedNode(VerseInc::EAstNodeType::MacroCall, Source, true, TQueryHandle<FType>()));
				const int32 Block = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, Source, false, TQueryHandle<FType>(), Statements);
				OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), Block);
				return true;
			}
		}

		// Here we explicitly opt-in types we're fine with casing on for now
		const TQueryHandle<FDefinition> EqOp = FindComparableEqualOp(Table);
		const TQueryHandle<FFunctionType>& EqOpSignatureType = EqOp.Get()->BuiltIn.Get()->Signature.FunctionType;
		TQueryHandle<FFunctionType> FunctionType;

		// An invalid pattern, e.g. `(E.A = E.B)` or `"a" + "b"`, has already been reported, and its type may be a flow type
		// that can't be constrained or used as a parameter type here. It uses the generic comparison.
		if (!bIsInvalidPattern
			&& (CaseKind == ETypeKind::Logic || CaseKind == ETypeKind::Int || CaseKind == ETypeKind::Char8 || CaseKind == ETypeKind::Char32 || IsStringType(Analysis, *CaseNormalType.Get())))
		{
			if (!ConstrainToNormalType(Analysis, CaseType, CaseNormalType))
			{
				return false;
			}
		}
		else if (!bIsInvalidPattern && CaseKind == ETypeKind::Enumeration)
		{
			if (!ConstrainToNormalType(Analysis, CaseType, CaseNormalType))
			{
				return false;
			}
			FTypeList ArgumentTypes;
			ArgumentTypes.Types = {CaseType, CaseType};
			FunctionType = Context.Execute(FunctionTypeQuery, Context.Execute(TupleTypeQuery, MoveTemp(ArgumentTypes), 2), CaseType, EqOpSignatureType.Get()->Effects, FTypeVariableList(), false, false);

			if (RemainingEnumerators.RemoveSingle(Tree.GetIdentifier(CaseDomain).Definition) == 0)
			{
				if (!HasIgnoreUnreachableAttributeHack(Context, Expression))
				{
					ReportGlitch(Analysis.Glitches, Callback, VerseLegacy::EDiagnostic::ErrSemantic_UnreachableCases, "Duplicate (and unreachable) enum case");
				}
			}

			// if we've covered all our enumerators and we're not an open enum, then we can't fail, so we don't need to check
			// for a failure context
			if (RemainingEnumerators.IsEmpty() && !bEnumeratorIsOpen)
			{
				Chain.Else = PatternRange;

				// Look at all the unreachable cases that are left
				for (int32 UnreachableIndex = Index + 1; UnreachableIndex < Patterns.Num(); ++UnreachableIndex)
				{
					const VerseInc::CExpressionBase& UnreachablePattern = *Patterns[UnreachableIndex];
					// Check for @ignore_unreachable attribute
					if (HasIgnoreUnreachableAttributeHack(Context, UnreachablePattern))
					{
						continue;
					}

					if (UnreachableIndex == Patterns.Num() - 1 && IsWildcardCase(Words, Arms.Last().Domain))
					{
						// if there was exactly one extra case and it's the wildcard case, then it's just a warning
						ReportGlitch(Analysis.Glitches, UnreachablePattern, VerseLegacy::EDiagnostic::WarnSemantic_UnreachableCases,
							uLang::CUTF8String("Unreachable wildcard ('%s') case when using a closed enumerator.", Words.Wildcard.AsCString()));
					}
					else
					{
						ReportGlitch(Analysis.Glitches, UnreachablePattern, VerseLegacy::EDiagnostic::ErrSemantic_UnreachableCases, "Unreachable enum case");
						OutNode = AddCaseError(Analysis, MacroCall);
						return true;
					}
				}
				break;
			}
		}
		else if (CaseKind == ETypeKind::Union && Union.RemainingVariants.IsEmpty() && !Union.bIsOpen)
		{
			// Every variant has an arm, so the `case` can't fail
			Chain.Else = WrapPayloadWithBindingInits(Analysis, Arms[Index], ArmSource, PatternRange);

			for (int32 UnreachableIndex = Index + 1; UnreachableIndex < Patterns.Num(); ++UnreachableIndex)
			{
				const VerseInc::CExpressionBase& UnreachablePattern = *Patterns[UnreachableIndex];
				if (HasIgnoreUnreachableAttributeHack(Context, UnreachablePattern))
				{
					continue;
				}

				if (UnreachableIndex == Patterns.Num() - 1 && IsWildcardCase(Words, Arms.Last().Domain))
				{
					ReportGlitch(Analysis.Glitches, UnreachablePattern, VerseLegacy::EDiagnostic::WarnSemantic_UnreachableCases,
						uLang::CUTF8String("Unreachable wildcard ('%s') case when all union variants are covered.", Words.Wildcard.AsCString()));
				}
				else if (!Arms[UnreachableIndex].HasValueSubExpr())
				{
					ReportGlitch(Analysis.Glitches, UnreachablePattern, VerseLegacy::EDiagnostic::ErrSemantic_UnreachableCases, "Unreachable union variant case");
					OutNode = AddCaseError(Analysis, MacroCall);
					return true;
				}
			}
			break;
		}
		else if (CaseKind == ETypeKind::Float)
		{
			ReportGlitch(Analysis.Glitches, Callback, VerseLegacy::EDiagnostic::ErrSemantic_InvalidCasePattern, "Floating-point literals are not currently supported in case patterns.");
		}

		// Given a final case pattern like:
		//
		//     42 => foo
		//
		// we emit:
		//
		//     if (value <> 42):
		//         false?
		//     foo
		//
		// instead of the normal `if (value = 42)` with an `else`. This avoids having to give a type to the bottom value
		// returned by `false?`.
		const bool bIsLast = Index == Patterns.Num() - 1;

		if (FunctionType.IsNullOrEmpty())
		{
			// string literals use the array ops which are generic, so resolve the signature here. The flow types of the
			// type variable are those of the call alone: the callee keeps none.
			TArray<FInstantiatedTypeVariable> InstantiatedTypeVariables;
			if (!InstantiateFunction(Analysis, EqOp, -1, FunctionType, InstantiatedTypeVariables))
			{
				return false;
			}
		}

		const FTupleType* ParamTypes = GetNormalType(Analysis, FunctionType.Get()->ParamsType).Get()->As<FTupleType>();
		checkf(ParamTypes != nullptr && ParamTypes->Elements.Num() == 2, TEXT("EqOp should take two parameters"));
		const TQueryHandle<FType> ExpectedType = ParamTypes->Elements[0];

		// As CaseConditionBlock, in a scope of its own that nothing is defined in: the value compared with the pattern, each
		// with the type of the first parameter applied to it
		const bool bCompareFullValue = CaseDomainNodeType == VerseInc::EAstNodeType::Invoke_MakeUnion && Arms[Index].HasValueSubExpr();
		FAnalyzedIdentifier ValueIdentifier;
		ValueIdentifier.Definition = ValueVar;
		int32 ValueUse = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, ArmSource, false, ValueType, ValueIdentifier);
		if (!ApplyTypeToExpression(Analysis, ExpectedType, ValueType, ValueUse, VerseLegacy::EDiagnostic::ErrSemantic_CaseTypeMismatch, "This case expects", "the case value", ValueUse))
		{
			return false;
		}

		// A tag-only arm's pattern is replaced by the tag, so it isn't converted to the comparison's parameter type
		const bool bCompareVariantTag = !PatternVariant.IsNullOrEmpty() && CaseKind == ETypeKind::Union && !bCompareFullValue;
		if (bCompareVariantTag)
		{
			AddVariantTagOperands(Analysis, PatternVariant, ArmSource, ValueUse, CaseDomain);
		}
		else if (!ApplyTypeToExpression(Analysis, ExpectedType, CaseType, CaseDomain, VerseLegacy::EDiagnostic::ErrSemantic_CaseTypeMismatch, "This case expects", "the case pattern value",
			CaseDomain))
		{
			return false;
		}
		TArray<int32, TInlineAllocator<2>> Conditions;
		Conditions.Add(AddCaseComparison(Analysis, ArmSource, bIsLast, FunctionType, ValueUse, CaseDomain));

		// The values among the arguments of a variant's pattern: of the last arm each is a guard of its own
		TArray<int32> LastArmValueGuards;
		if (!PatternVariant.IsNullOrEmpty() && !bCompareFullValue)
		{
			TArray<int32> ValueMatches;
			if (!EmitVariantArmValueMatches(Analysis, PatternVariant, Arms[Index], Callback, ValueVar, ValueType, bIsLast, ValueMatches))
			{
				return false;
			}
			for (const int32 ValueMatch : ValueMatches)
			{
				if (bIsLast)
				{
					LastArmValueGuards.Add(Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, ArmSource, false, Tree.Nodes[ValueMatch].ResultType, MakeArrayView(&ValueMatch, 1)));
				}
				else
				{
					Conditions.Add(ValueMatch);
				}
			}
		}
		const int32 CaseConditionBlock = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, ArmSource, false, Tree.Nodes[Conditions.Last()].ResultType, Conditions);

		const int32 ArmResult = WrapPayloadWithBindingInits(Analysis, Arms[Index], ArmSource, PatternRange);

		if (!bIsLast)
		{
			Chain.Ifs.Add(FCaseIf{ArmSource, CaseConditionBlock, ArmResult});
			continue;
		}

		// As CaseBlock, in a scope of its own that nothing is defined in.
		// We could let QueryValue do this check for us but then we'd have to map it to a VST node.
		TArray<int32, TInlineAllocator<2>> CaseBlockStatements;
		bool bDecidesAllowed = false;
		if (!ExprCtx.AllowedEffects.Allows(EVerseEffect::Decides, bDecidesAllowed))
		{
			return false;
		}
		if (!bDecidesAllowed)
		{
			ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed,
				bEnumeratorIsOpen
					? uLang::CUTF8String("Case might fail because its argument is an open enumeration type `%s`, and doesn't have a default clause (e.g. _ => {}).", EnumerationName.AsCString())
				: Union.bIsOpen
					? uLang::CUTF8String("Case might fail because its argument is an open union type `%s`, and doesn't have a default clause (e.g. _ => {}).", AsCode(Context, *Union.Type.Get()).AsCString())
					: uLang::CUTF8String("Case might fail because it doesn't handle all possible values and doesn't have a default clause (e.g. _ => {})."));
		}
		else
		{
			// `false?`, mapped as the arm, in an `if` of `void` with no mapping: of the condition, and then of each guard
			TArray<int32, TInlineAllocator<2>> Guards;
			Guards.Add(CaseConditionBlock);
			Guards.Append(LastArmValueGuards);
			for (const int32 Guard : Guards)
			{
				const int32 False = Tree.AddLogic(ArmSource, false, TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::True)), FAnalyzedLogic{false});
				int32 QueryValue = -1;
				if (!AnalyzeMadeQueryValue(Analysis, Callback, False, ExprCtx, QueryValue))
				{
					return false;
				}
				CaseBlockStatements.Add(Tree.AddIf(ArmSource, false, TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Void)), FAnalyzedIf{Guard, QueryValue, -1}));
			}
		}
		CaseBlockStatements.Add(ArmResult);

		// As ReplaceMapping(*Callback, CaseBlock): mapped as the arm. As CExprCodeBlock::GetResultType: the type of the range.
		Chain.Else = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, ArmSource, true, Tree.Nodes[ArmResult].ResultType, CaseBlockStatements);
	}

	// As ReplaceMapping(*MacroCallAst, ResultAst): the block of the definition of the value and the chain takes the place
	// of the macro call, with its mapping
	const int32 ChainNode = AddCaseChain(Tree, Chain);
	check(Chain.Else != -1);
	const int32 Statements[2] = {ValueDefinition, ChainNode};
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, Source, true, Tree.Nodes[ChainNode].ResultType, MakeArrayView(Statements));
	return true;
}
