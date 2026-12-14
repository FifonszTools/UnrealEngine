// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExpressionAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"

// `set X` and `set X = Value`, as AnalyzeSet and AnalyzeAssignment of the legacy analyzer.
// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FAssignmentWords
{
	// The module and the name of the interface whose classes are told of each write of a `var` (ImplementsPropertyChangedInterface)
	uLang::CUTF8String PropertyChangedInterfaceModulePath;
	uLang::CUTF8String PropertyChangedInterfaceName;

	// As Verse::Version::SetMutatesFallibility
	uint32 SetMutatesFallibilityVersion = 0;
};
NESS_REFLECT_STRUCT(, FAssignmentWords, void, PropertyChangedInterfaceModulePath, PropertyChangedInterfaceName, SetMutatesFallibilityVersion);

static FAssignmentWords MakeAssignmentWords()
{
	FAssignmentWords Words;
	Words.PropertyChangedInterfaceModulePath = "/Verse.org/Native";
	Words.PropertyChangedInterfaceName = "property_changed_interface";
	Words.SetMutatesFallibilityVersion = VerseLegacy::Verse::Version::SetMutatesFallibility;
	return Words;
}

void AddAssignmentAnalysis(FQueryRegistration& Registration)
{
	Registration.AddData(MakeAssignmentWords());
}

// As ValidateReferenceType (LSA:15741-15772): the reference type of Expression, a node of the tree, null if it has none,
// which is reported unless its type is the unknown type. False if not handled.
static bool ValidateReferenceType(FExpressionAnalysis& Analysis, int32 Expression, TQueryHandle<FType>& OutReferenceType)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	const FAnalyzedNode& Node = Tree.Nodes[Expression];

	OutReferenceType = TQueryHandle<FType>();
	if (IsUnknownType(Analysis, Node.ResultType))
	{
		return true;
	}
	const TQueryHandle<FType> NormalType = GetNormalType(Analysis, Node.ResultType);
	if (NormalType.Get()->Kind == ETypeKind::Reference)
	{
		OutReferenceType = NormalType;
		return true;
	}

	if (!Node.bMapped || Tree.FindVstNode(Expression) != nullptr)
	{
		// TODO: the glitch is on _Context._VstNode where the expression has no mapping, and on the Vst node of an
		// expression that is mapped to one no desugared node has
		return false;
	}
	const VerseInc::CExpressionBase& Source = *Tree.GetSource(Expression);
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Data && !Tree.GetIdentifier(Expression).Definition.Get()->bVar)
	{
		ReportGlitch(Analysis.Glitches, Source, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			uLang::CUTF8String("Cannot assign to this value because `%s` is not declared with `var`; add `var` to that declaration to make it assignable.",
				GetQualifiedName(*Tree.GetIdentifier(Expression).Definition.Get()).AsCString()));
		return true;
	}
	const TQueryHandle<FType> PrintedType = GetPrintedType(Analysis, NormalType);
	if (PrintedType.IsNullOrEmpty())
	{
		// TODO: the code of a type with the type of a class identifier in it: with what a class satisfies in AsCode
		return false;
	}
	ReportGlitch(Analysis.Glitches, Source, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
		uLang::CUTF8String("The assignment's left hand expression type `%s` cannot be assigned to", AsCode(Analysis.Context, *PrintedType.Get()).AsCString()));
	return true;
}

bool AnalyzeSet(FExpressionAnalysis& Analysis, const VerseInc::CExprSet& Set, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeSet (LSA:15774-15834)
	FAnalyzedExpression& Tree = Analysis.Tree;

	if (Set._bIsLive)
	{
		// TODO: `set live`, ErrSemantic_UnknownIdentifier where reactive programming is not enabled (LSA:15776-15787), and
		// the capture scope its value is analyzed in (LSA:23333-23343): with reactive values
		return false;
	}

	FExprCtx OperandCtx = ExprCtx;
	if (VerseLegacy::VerseFN::UploadedAtFNVersion::DisallowSetExprOutsideAssignment(Analysis.UploadedAtFNVersion))
	{
		// Disallow `set` outside of assignment: `set X = 5` is ok, `set X` is not
		if (!ExprCtx.bOuterIsAssignmentLhs)
		{
			// As ReplaceNodeWithError: the error has the `set`, whose operand is not analyzed and is no node of the tree
			ReportGlitch(Analysis.Glitches, Set, VerseLegacy::EDiagnostic::ErrSemantic_SetExprUsedOutsideAssignment,
				"`set ...` cannot appear on its own; it can only be used in the left-hand side of an assignment, e.g. `set X = 2`");
			OutNode = AddError(Analysis, Set);
			return true;
		}
		OperandCtx = OperandCtx.WithOuterIsAssignmentLhs(false);
	}

	int32 OperandNode = -1;
	if (!AnalyzeExpression(Analysis, *Set.Operand(), OperandCtx.WithInReferenceableContext().WithInSetContext(), OperandNode))
	{
		return false;
	}

	if (ExprCtx.bIsMapRemoval)
	{
		// TODO: `set M[K] : false`, whose operand is a call of RemoveKey (LSA:15810-15824): with the calls of a value that is
		// no function. AnalyzeDefinition leaves the definition it is the left side of not handled.
		return false;
	}

	// The type is the reference type of the operand, the unknown type of an operand with none. The `set` stays where it is.
	TQueryHandle<FType> OperandType;
	if (!ValidateReferenceType(Analysis, OperandNode, OperandType))
	{
		return false;
	}
	if (OperandType.IsNullOrEmpty())
	{
		OperandType = Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	}
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_Set, GetSourceId(Analysis, Set), IsMapped(Set), OperandType, MakeArrayView(&OperandNode, 1));
	return true;
}

// As ImplementsPropertyChangedInterface (LSA:5951-5968): whether Class or a class it inherits from has the interface of
// that path among the super interfaces written for it. False if not handled.
static bool ImplementsPropertyChangedInterface(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Class, bool& bOutImplements)
{
	IQueryContext& Context = Analysis.Context;
	const FAssignmentWords& Words = *Context.GetQueryData<FAssignmentWords>();

	// What the program has at that path: no class implements an interface that is not there
	bOutImplements = false;
	const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Analysis.Project, Words.PropertyChangedInterfaceModulePath);
	const TArray<TQueryHandle<FDefinition>> Interfaces = FindModuleDefinitions(Context, Module, Words.PropertyChangedInterfaceName);
	if (Interfaces.IsEmpty())
	{
		return true;
	}

	TArray<TQueryHandle<FDefinition>> Visited;
	for (TQueryHandle<FDefinition> Super = Class; !Super.Identity.IsZero();)
	{
		if (Visited.Contains(Super))
		{
			// A ring of classes
			return false;
		}
		Visited.Add(Super);

		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Analysis.Project, Super).Get();
		if (SuperTypes.Kind != ESuperTypesKind::Analyzed)
		{
			// TODO: a class whose super types are not handled, as one with a built-in super class (SuperTypesQuery)
			return false;
		}
		for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
		{
			if (Interfaces.Contains(SuperInterface.Definition))
			{
				bOutImplements = true;
				return true;
			}
		}
		Super = SuperTypes.SuperClass.Definition;
	}
	return true;
}

// As FindPropertyInterfaceChangedVarLhs (LSA:23156-23214), of Lhs, the analyzed left side of an assignment: whether the
// `var` it writes is of a class that is told of the write. False if not handled.
static bool FindPropertyInterfaceChangedVarLhs(FExpressionAnalysis& Analysis, int32 Lhs, bool& bOutFound)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;

	bOutFound = false;
	if (Tree.Nodes[Lhs].GetNodeType() != VerseInc::EAstNodeType::Invoke_Set)
	{
		return true;
	}

	// Walk down partial writes (Arr[I], Map[K], S.F) to the root var being written
	int32 It = Tree.GetChildren(Lhs)[0];
	for (;;)
	{
		// As RemoveSubscripts (LegacyExpression.cpp:1697-1713)
		for (int32 Container = -1; IsSubscriptCall(Analysis, It, Container);)
		{
			It = Container;
		}
		if (Tree.Nodes[It].GetNodeType() == VerseInc::EAstNodeType::Invoke_PointerToReference)
		{
			It = Tree.GetChildren(It)[0];
		}
		if (Tree.Nodes[It].GetNodeType() != VerseInc::EAstNodeType::Identifier_Data)
		{
			return true;
		}

		const FAnalyzedIdentifier& StructMember = Tree.GetIdentifier(It);
		const FDefinition& StructData = *StructMember.Definition.Get();
		EClassDefinitionKind StructKind = EClassDefinitionKind::Class;
		if (IsLocal(StructData) || !IsSourceMember(StructData) || StructData.Scope.Get()->Kind != EScopeKind::Class
			|| GetClassMacroCall(Analysis.Context, *StructData.Scope.Get()->Type.Get(), StructKind) == nullptr || StructKind != EClassDefinitionKind::Struct)
		{
			break;
		}
		if (StructMember.Context == -1)
		{
			// A member read from nothing is no such var
			return true;
		}
		It = StructMember.Context;
	}

	const FAnalyzedIdentifier& IdentifierData = Tree.GetIdentifier(It);
	const FDefinition& Data = *IdentifierData.Definition.Get();
	if (IsLocal(Data) || !IsSourceMember(Data) || Data.Scope.Get()->Kind != EScopeKind::Class)
	{
		return true;
	}

	const TQueryHandle<FDefinition>& Class = Data.Scope.Get()->Type;
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (GetClassMacroCall(Analysis.Context, *Class.Get(), ClassKind) == nullptr)
	{
		// TODO: a scope of a class whose definition has no class macro: no form that is handled has one (GetClassMacroCall)
		return false;
	}
	if (ClassKind == EClassDefinitionKind::Interface)
	{
		// The scope of an interface is no class's
		return true;
	}

	// As IsPropertyChangedInterfaceClassVar: a `var` that is not native
	if (!Data.bVar)
	{
		return true;
	}
	bool bImplements = false;
	if (!ImplementsPropertyChangedInterface(Analysis, Class, bImplements))
	{
		return false;
	}
	if (!bImplements)
	{
		return true;
	}
	const FDefinitionAttributes& Attributes = *Analysis.Context.Execute(DefinitionAttributesQuery, Analysis.Project, IdentifierData.Definition).Get();
	const ESpecifier Native = Attributes.bNotHandled ? ESpecifier::NotHandled : IsNative(*Analysis.Context.Execute(BuiltInTableQuery).Get(), Attributes);
	bOutFound = Native == ESpecifier::No;
	return Native != ESpecifier::NotHandled;
}

bool AnalyzeAssignment(FExpressionAnalysis& Analysis, const VerseInc::CExprAssignment& Assignment, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeAssignment and AnalyzeAssignment_Internal (LSA:23293-23390)
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	if (Assignment.Op() != VerseInc::CExprAssignment::EOp::assign)
	{
		// TODO: `+=` and the other compound assignments, each a call of its operator with the left side as the first
		// argument, which is analyzed already (SynthesizeAssignOpCall, LSA:23404-23434), and ErrSemantic_Unsupported of
		// `set live` with one: with operators
		return false;
	}

	FAnalyzedAssignment Analyzed;
	Analyzed.Op = static_cast<uint8>(Assignment.Op());
	if (!AnalyzeExpression(Analysis, *Assignment.Lhs(), ExprCtx.WithOuterIsAssignmentLhs(true).WithInReferenceableContext(), Analyzed.Lhs))
	{
		return false;
	}

	bool bPropertyInterfaceChangedVar = false;
	if (!FindPropertyInterfaceChangedVarLhs(Analysis, Analyzed.Lhs, bPropertyInterfaceChangedVar) || bPropertyInterfaceChangedVar)
	{
		// TODO: a write of a `var` of a class that implements `property_changed_interface` is a block that keeps the
		// context, assigns and calls `OnPropertyChangedFromVerse` of it (TryAnalyzePropertyInterfaceVarAssignment,
		// LSA:23217-23291): with the members of a value
		return false;
	}

	// Is the Lhs type a reference to mutable? If not, it can't be assigned to: the type is the unknown type, and the right
	// side is not analyzed
	TQueryHandle<FType> LhsType;
	if (!ValidateReferenceType(Analysis, Analyzed.Lhs, LhsType))
	{
		return false;
	}
	if (LhsType.IsNullOrEmpty())
	{
		OutNode = Tree.AddAssignment(GetSourceId(Analysis, Assignment), IsMapped(Assignment), Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Unknown), Analyzed);
		return true;
	}
	const FReferenceType& LhsReferenceType = *LhsType.Get()->As<FReferenceType>();

	// Ensure that these effectful assignment operators aren't used in a non-control-scope data member initializer
	if (Analysis.DataMembers.ContainsByPredicate(&EnclosingScopeIsNotControl))
	{
		ReportGlitch(Analysis.Glitches, Assignment, VerseLegacy::EDiagnostic::ErrSemantic_CannotInitDataMemberWithSideEffect,
			"Expressions with side effects cannot be used when defining data-members.");
	}

	if (Tree.Nodes[Analyzed.Lhs].GetNodeType() != VerseInc::EAstNodeType::Invoke_Set)
	{
		// TODO: a left side with a reference type that is no `set`, which the legacy analyzer expects not to be
		// (ULANG_ENSURE, LSA:23333): with the first form that has one
		return false;
	}

	// The `set` is not live (AnalyzeSet): the right side is in the scope and the context the assignment is in.
	// Analyze the RHS subexpression
	if (!AnalyzeExpression(Analysis, *Assignment.Rhs(), ExprCtx.WithResultIsUsed(LhsReferenceType.NegativeValueType), Analyzed.Rhs))
	{
		return false;
	}

	// If the RHS might fail, warn that the current behavior is deprecated and will eventually change
	if (Tree.CanFail(Analyzed.Rhs, Analysis.UploadedAtFNVersion))
	{
		if (!Tree.Nodes[Analyzed.Rhs].bMapped || Tree.FindVstNode(Analyzed.Rhs) != nullptr)
		{
			// TODO: the glitch is on _Context._VstNode where the expression has no mapping, and on the Vst node of an
			// expression that is mapped to one no desugared node has
			return false;
		}
		const VerseInc::CExpressionBase& RhsSource = *Tree.GetSource(Analyzed.Rhs);
		if (Analysis.Scope.Get()->Package.Get()->EffectiveVerseVersion < Context.GetQueryData<FAssignmentWords>()->SetMutatesFallibilityVersion)
		{
			ReportGlitch(Analysis.Glitches, RhsSource, VerseLegacy::EDiagnostic::WarnSemantic_DeprecatedFailureOnSetRhs);
		}
		else
		{
			ReportGlitch(Analysis.Glitches, RhsSource, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Failure in the right operand of 'set ... = ...' is not yet implemented.");
		}
	}

	// Apply the LHS pointer's value type to the RHS value
	if (!ApplyTypeToExpression(Analysis, LhsReferenceType.NegativeValueType, LhsReferenceType.PositiveValueType, Analyzed.Rhs, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			"This assignment expects", "the assigned value", Analyzed.Rhs))
	{
		return false;
	}

	// The assignment stays where it is. The assigned data definition's `dictates` requirement is checked when its identifier
	// is resolved.
	OutNode = Tree.AddAssignment(GetSourceId(Analysis, Assignment), IsMapped(Assignment), LhsReferenceType.PositiveValueType, Analyzed);
	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	return RequireEffects(Analysis, OutNode, EffectSets.Transacts & ~EffectSets.Dictates, ExprCtx.AllowedEffects, "assignment");
}
