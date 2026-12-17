// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExpressionAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/CastAnalysis.h"
#include "Compiler/ParametricTypeAnalysis.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExtensionMethodAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/InitializerSelfAnalysis.h"
#include "Compiler/LocalFunctionAnalysis.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeFormerAnalysis.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/UnknownIdentifierAnalysis.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include <limits>

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// A call, as AnalyzeInvocation of the legacy analyzer, and the choice among the functions its callee names, as
// ResolveOverloadedCallee.
// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The names AnalyzeInvocation takes by name
struct FCallWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// What a call of is a type: `tuple`, `subtype`, `castable_subtype`, `concrete_subtype`, `castable_concrete_subtype`, `generator`
	TOffsetArray<FOffsetString> TypeFormers;

	// The name of the package of the built-in definitions, as CSemanticProgram::Initialize gives it: `$BuiltIn`
	FOffsetString BuiltInPackage;
};
NESS_REFLECT_STRUCT(, FCallWords, void, TypeFormers, BuiltInPackage);

// From the reserved symbols of the legacy compiler
static FCallWords MakeCallWords()
{
	using VerseLegacy::EReservedSymbol;

	FCallWords Words;
	for (const EReservedSymbol Symbol : {EReservedSymbol::Tuple, EReservedSymbol::Subtype, EReservedSymbol::CastableSubtype, EReservedSymbol::ConcreteSubtype,
			EReservedSymbol::CastableConcreteSubtype, EReservedSymbol::Generator})
	{
		Words.TypeFormers.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(Symbol)));
	}
	Words.BuiltInPackage = "$BuiltIn";
	return Words;
}

void AddCallAnalysis(FQueryRegistration& Registration)
{
	Registration.AddData(MakeCallWords());
}

// As IsIdentifierSymbol (LSA:15837-15844), of the name of a type former
static bool IsTypeFormerName(const FCallWords& Words, const VerseInc::CExpressionBase& MaybeIdentifier)
{
	if (MaybeIdentifier.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return false;
	}
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(MaybeIdentifier);
	return !Identifier.Context() && !Identifier.Qualifier()
		&& Words.TypeFormers.ContainsByPredicate([&Identifier](const uLang::CUTF8String& Word) { return Word.ToStringView() == Identifier._Symbol.GetText(); });
}

// As SOverload (LSA:12795-12801): a function of a set, with the type it is called through
struct FOverload
{
	TQueryHandle<FDefinition> Definition;
	TArray<FInstantiatedTypeVariable> InstantiatedTypeVariables;
	TQueryHandle<FFunctionType> FunctionType;
};

// The type of the signature of the function of Overload, which InstantiateFunction answered for: what it is instantiated
// from, with its type variables
static TQueryHandle<FFunctionType> GetSignatureFunctionType(FExpressionAnalysis& Analysis, const FOverload& Overload)
{
	const FDefinition& Definition = *Overload.Definition.Get();
	if (IsBuiltIn(Definition))
	{
		return Definition.BuiltIn.Get()->Signature.FunctionType;
	}
	if (Overload.InstantiatedTypeVariables.IsEmpty())
	{
		return Overload.FunctionType;
	}
	return Analysis.Context.Execute(FunctionSignatureQuery, Analysis.Project, Overload.Definition).Get()->PositiveType;
}

// As FormatOverloadList (LSA:12850-12865), with DescribeAmbiguousDefinition of each function (LSA:12804-12846), which
// prints the parameter types of its signature: a type variable by its name. False if the code of a type is not handled.
static bool FormatOverloadList(FExpressionAnalysis& Analysis, const TArray<FOverload>& Overloads, uLang::CUTF8String& OutList)
{
	IQueryContext& Context = Analysis.Context;
	uLang::CUTF8StringBuilder StringBuilder;
	for (const FOverload& Overload : Overloads)
	{
		const FDefinition& Definition = *Overload.Definition.Get();
		// The parameters of a method of an instance of a parametric class can have a flow type of the analysis: its child
		const TQueryHandle<FType> ParamsType = GetPrintedType(Analysis, GetSignatureFunctionType(Analysis, Overload).Get()->ParamsType);
		uLang::CUTF8String ParameterList;
		if (ParamsType.IsNullOrEmpty() || !FormatParameterList(Context, ParamsType, ParameterList))
		{
			return false;
		}
		const uLang::CUTF8String& PackageName = IsBuiltIn(Definition) ? uLang::CUTF8String(Context.GetQueryData<FCallWords>()->BuiltInPackage) : Definition.Scope.Get()->Package.Get()->Settings.Get()->Name;
		StringBuilder.Append("\n    ");
		StringBuilder.Append(uLang::CUTF8String("%s %s(%s) in package %s", ToString(EDefinitionKind::Function), GetQualifiedName(Definition).AsCString(), ParameterList.AsCString(),
			PackageName.AsCString()));
	}
	OutList = StringBuilder.MoveToString();
	return true;
}

// As ResolveOverloads (LSA:16049-16094). OutOverloads: each of FunctionOverloads with its type. OutResolvedOverloads: those
// of them whose parameters ArgumentsType matches, or ExtensionArgumentsType of an extension method where that is not null.
// ContextNode: what is on the left of the dot of the callee, -1 if nothing is. A function with type variables is
// instantiated before it is matched, and each of the set has its own flow types. False if not handled.
static bool ResolveOverloads(FExpressionAnalysis& Analysis, const TArray<TQueryHandle<FDefinition>>& FunctionOverloads, int32 ContextNode, const TQueryHandle<FType>& ArgumentsType,
	const TQueryHandle<FType>& ExtensionArgumentsType, TArray<FOverload>& OutOverloads, TArray<FOverload>& OutResolvedOverloads)
{
	// Gather the list of overloads that match the provided arguments
	for (const TQueryHandle<FDefinition>& OverloadedFunction : FunctionOverloads)
	{
		FOverload Overload;
		Overload.Definition = OverloadedFunction;
		if (!InstantiateFunction(Analysis, OverloadedFunction, ContextNode, Overload.FunctionType, Overload.InstantiatedTypeVariables))
		{
			return false;
		}
		OutOverloads.Add(Overload);

		// The extension arguments are those of a function that is an extension field (LSA:16064-16072)
		EExtensionFieldAccessorKind AccessorKind = EExtensionFieldAccessorKind::Function;
		if (!GetExtensionFieldAccessorKind(Analysis.Context, Analysis.Project, OverloadedFunction, AccessorKind))
		{
			return false;
		}
		const TQueryHandle<FType>& Type1 = ExtensionArgumentsType.IsNullOrEmpty() || AccessorKind == EExtensionFieldAccessorKind::Function ? ArgumentsType : ExtensionArgumentsType;
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		switch (Matches(Relation, Type1, Overload.FunctionType.Get()->ParamsType))
		{
		case ESubtype::Yes:
			OutResolvedOverloads.Add(Overload);
			break;
		case ESubtype::No:
			break;
		case ESubtype::NotHandled:
		default:
			return false;
		}
	}

	// As _LowerIdenticalFunctions, which built-in functions alone have
	const TArray<FOverload> OverloadSet = OutResolvedOverloads;
	OutResolvedOverloads.RemoveAllSwap([&OverloadSet](const FOverload& ResolvedOverload)
	{
		const FDefinition& Definition = *ResolvedOverload.Definition.Get();
		if (!IsBuiltIn(Definition))
		{
			return false;
		}
		for (const TQueryHandle<FBuiltInDefinition>& LowerIdenticalFunction : Definition.BuiltIn.Get()->LowerIdenticalFunctions)
		{
			if (OverloadSet.ContainsByPredicate([&LowerIdenticalFunction](const FOverload& Overload) { return Overload.Definition.Get()->BuiltIn == LowerIdenticalFunction; }))
			{
				return true;
			}
		}
		return false;
	});
	return true;
}

bool ResolveOverloadedCallee(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Invocation, const FOverloadedCallee& OverloadedCallee, int32& InOutArgument, int32& OutCallee)
{
	IQueryContext& Context = Analysis.Context;
	const int32 Argument = InOutArgument;
	OutCallee = -1;

	// "Qualifier (super:) cannot be used on overloaded functions" (LSA:16172-16176) is of no callee: a name with `(super:)`
	// means the one function being defined (AnalyzeIdentifier)

	// An error has the unknown type
	TQueryHandle<FType> ArgumentsType = Analysis.Tree.Nodes[Argument].ResultType;
	if (ArgumentsType.IsNullOrEmpty())
	{
		ArgumentsType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	}

	// As the type of what CreateExtensionArgument or PrependImplicitSelfArgument made (LSA:16783-16801), which a set with
	// no extension field does not read until nothing matches
	bool bExtensionFields = false;
	EExtensionFieldAccessorKind FirstAccessorKind = EExtensionFieldAccessorKind::Function;
	for (int32 Index = 0; Index < OverloadedCallee.FunctionOverloads.Num(); ++Index)
	{
		EExtensionFieldAccessorKind AccessorKind = EExtensionFieldAccessorKind::Function;
		if (!GetExtensionFieldAccessorKind(Context, Analysis.Project, OverloadedCallee.FunctionOverloads[Index], AccessorKind))
		{
			return false;
		}
		bExtensionFields |= AccessorKind != EExtensionFieldAccessorKind::Function;
		if (Index == 0)
		{
			FirstAccessorKind = AccessorKind;
		}
	}
	TQueryHandle<FType> ExtensionArgumentsType;
	if (bExtensionFields && !GetExtensionArgumentsType(Analysis, OverloadedCallee.Context, Argument, ExtensionArgumentsType))
	{
		return false;
	}

	// Gather the list of overloads that match the provided arguments
	TArray<FOverload> Overloads;
	TArray<FOverload> ResolvedOverloads;
	if (!ResolveOverloads(Analysis, OverloadedCallee.FunctionOverloads, OverloadedCallee.Context, ArgumentsType, ExtensionArgumentsType, Overloads, ResolvedOverloads))
	{
		return false;
	}

	// A function of the root that is written after the call is not made where the legacy analyzer resolves it. Where the
	// call does not choose one that is, it is resolved by the others, as the legacy analyzer has it: several are the
	// overloads, and one is the function the name means.
	TArray<TQueryHandle<FDefinition>> EarlierOverloads;
	if (GetDefinitionsBeforeUse(Analysis, OverloadedCallee.Identifier, OverloadedCallee.FunctionOverloads, EarlierOverloads)
		&& (ResolvedOverloads.Num() != 1 || !EarlierOverloads.Contains(ResolvedOverloads[0].Definition)))
	{
		if (EarlierOverloads.Num() != 1)
		{
			FOverloadedCallee EarlierCallee = OverloadedCallee;
			EarlierCallee.FunctionOverloads = EarlierOverloads;
			return !EarlierOverloads.IsEmpty() && ResolveOverloadedCallee(Analysis, Invocation, EarlierCallee, InOutArgument, OutCallee);
		}
		ResolvedOverloads = Overloads.FilterByPredicate([&EarlierOverloads](const FOverload& Overload) { return Overload.Definition == EarlierOverloads[0]; });
	}

	if (ResolvedOverloads.Num() == 1)
	{
		// If exactly one overload matched the provided arguments, replace the callee with the resolved function
		EExtensionFieldAccessorKind AccessorKind = EExtensionFieldAccessorKind::Function;
		if (!GetExtensionFieldAccessorKind(Context, Analysis.Project, ResolvedOverloads[0].Definition, AccessorKind))
		{
			return false;
		}
		if (AccessorKind == EExtensionFieldAccessorKind::Function)
		{
			return ResolveOverloadedIdentifier(Analysis, OverloadedCallee, Invocation, ResolvedOverloads[0].Definition, ResolvedOverloads[0].FunctionType,
				ResolvedOverloads[0].InstantiatedTypeVariables, OutCallee);
		}

		// Context is used as first argument (LSA:16213-16225)
		FOverloadedCallee CalleeWithNoContext = OverloadedCallee;
		CalleeWithNoContext.Context = -1;
		int32 ExtensionArgument = -1;
		if (!AddExtensionArgument(Analysis, Invocation, OverloadedCallee.Context, Argument, ExtensionArgument) || ExtensionArgument == -1
			|| !ResolveOverloadedIdentifier(Analysis, CalleeWithNoContext, Invocation, ResolvedOverloads[0].Definition, ResolvedOverloads[0].FunctionType,
				ResolvedOverloads[0].InstantiatedTypeVariables, OutCallee))
		{
			return false;
		}
		InOutArgument = ExtensionArgument;
		return true;
	}
	if (!OverloadedCallee.TypeOverload.Identity.IsZero())
	{
		// TODO: "None of overloaded functions matched, one last chance with the type itself": the call is a cast to the
		// type the name means too, after what is reported below (AnalyzeInvokeType, LSA:16802-16808): casts
		return false;
	}
	if (IsUnknownType(Analysis, ArgumentsType))
	{
		// If an error in the arguments produces an unknown arguments type, it will match all overloads. To avoid a spurious
		// error, just produce an error node.
		return true;
	}

	// The code of a flow type is its child's
	const TQueryHandle<FType> PrintedArgumentsType = GetPrintedType(Analysis, ArgumentsType);
	uLang::CUTF8String ArgumentList;
	if (PrintedArgumentsType.IsNullOrEmpty() || !FormatParameterList(Context, PrintedArgumentsType, ArgumentList))
	{
		return false;
	}

	if (!ResolvedOverloads.IsEmpty())
	{
		// Produce an error if more than one of the overloads matched the provided arguments
		uLang::CUTF8String OverloadList;
		if (!FormatOverloadList(Analysis, ResolvedOverloads, OverloadList))
		{
			return false;
		}
		ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousOverload,
			uLang::CUTF8String("Multiple overloads of the function match the provided arguments (%s). Could be any of:%s", ArgumentList.AsCString(), OverloadList.AsCString()));
		return true;
	}

	// No overload matched. Try to find overloaded definitions in another module that could be imported to solve the problem
	// (LSA:16237-16289): of the name of the extension methods where the first of the set is one
	const uLang::CUTF8String Name = FirstAccessorKind == EExtensionFieldAccessorKind::ExtensionMethod ? MakeExtensionFieldOpName(OverloadedCallee.Identifier.Name.ToStringView())
		: OverloadedCallee.Identifier.Name;
	TArray<TQueryHandle<FDefinition>> OutOfScopeFunctionOverloads;
	for (const TQueryHandle<FModuleMembers>& ModuleMembers : GetProgramModuleMembers(Context, Analysis.Project))
	{
		const FModuleMember* Member = FindMember(*ModuleMembers.Get(), Name);
		if (Member == nullptr)
		{
			continue;
		}
		for (const TOffsetArray<TQueryHandle<FDefinition>>* Definitions : {&Member->Declarations, &Member->BuiltInDefinitions})
		{
			for (const TQueryHandle<FDefinition>& Definition : *Definitions)
			{
				// Only add new functions found
				EDefinitionKind Kind = EDefinitionKind::Data;
				if (OverloadedCallee.FunctionOverloads.Contains(Definition))
				{
					continue;
				}
				if (!GetDefinitionKind(Context, *Definition.Get(), Kind))
				{
					return false;
				}
				if (Kind == EDefinitionKind::Function)
				{
					OutOfScopeFunctionOverloads.AddUnique(Definition);
				}
			}
		}
	}

	TArray<FOverload> OutOfScopeOverloads;
	TArray<FOverload> OutOfScopeResolvedOverloads;
	if (!bExtensionFields && !GetExtensionArgumentsType(Analysis, OverloadedCallee.Context, Argument, ExtensionArgumentsType))
	{
		return false;
	}
	if (!ResolveOverloads(Analysis, OutOfScopeFunctionOverloads, -1, ArgumentsType, ExtensionArgumentsType, OutOfScopeOverloads, OutOfScopeResolvedOverloads))
	{
		// Not handled where a function of the name in another module is not instantiated
		return false;
	}
	if (!OutOfScopeResolvedOverloads.IsEmpty())
	{
		// With the hint of a `using` that would find one (CreateGlitchForMissingUsing, LSA:16281-16288)
		TArray<TQueryHandle<FDefinition>> OutOfScopeFunctions;
		for (const FOverload& Overload : OutOfScopeResolvedOverloads)
		{
			OutOfScopeFunctions.Add(Overload.Definition);
		}
		uLang::CUTF8String Hint;
		if (!GetMissingUsingHint(Context, Analysis.Project, Analysis.Scope, OverloadedCallee.Identifier.Name, Name, OutOfScopeFunctions, Hint))
		{
			return false;
		}
		ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			uLang::CUTF8String("No overload of the function `%s` matches the provided arguments (%s)%s%s", OverloadedCallee.Identifier.Name.AsCString(), ArgumentList.AsCString(),
				CreateContextString(Analysis).AsCString(), Hint.AsCString()));
		return true;
	}

	// Produce an error if none of the overloads matched the provided arguments
	uLang::CUTF8String OverloadList;
	if (!FormatOverloadList(Analysis, Overloads, OverloadList))
	{
		return false;
	}
	uLang::CUTF8String ExtensionArgumentList;
	if (!ExtensionArgumentsType.IsNullOrEmpty())
	{
		const TQueryHandle<FType> PrintedExtensionArgumentsType = GetPrintedType(Analysis, ExtensionArgumentsType);
		if (PrintedExtensionArgumentsType.IsNullOrEmpty() || !FormatParameterList(Context, PrintedExtensionArgumentsType, ExtensionArgumentList))
		{
			return false;
		}
	}
	ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
		uLang::CUTF8String("No overload of the function `%s` matches the provided arguments (%s). Could be any of:%s", GetFunctionName(*Overloads[0].Definition.Get()).AsCString(),
			ArgumentList.AsCString(), OverloadList.AsCString()));
	if (!ExtensionArgumentsType.IsNullOrEmpty())
	{
		ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			uLang::CUTF8String("(Also tried with extension function arguments (%s))", ExtensionArgumentList.AsCString()));
	}
	return true;
}

// As _Op of the class of Invocation, 0 of a class with none
static uint8 GetInvocationOp(const VerseInc::CExprInvocation& Invocation)
{
	const VerseInc::EAstNodeType NodeType = Invocation.GetNodeType();
	if (NodeType == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
	{
		return static_cast<uint8>(static_cast<const VerseInc::CExprUnaryArithmetic&>(Invocation).Op());
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_BinaryArithmetic)
	{
		return static_cast<uint8>(static_cast<const VerseInc::CExprBinaryArithmetic&>(Invocation).Op());
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_Comparison)
	{
		return static_cast<uint8>(static_cast<const VerseInc::CExprComparison&>(Invocation).Op());
	}
	return 0;
}

// The argument of a call whose callee is an error, which is not analyzed and stays under the invocation: a tuple or a code
// block at the place of the call is a node of the tree with no type. -1 of an argument with a place of its own, where no
// node is. No local written under the argument is made. False if not handled.
static bool AddUnanalyzedArgument(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, int32& OutNode)
{
	const auto IsAtPlace = [](const VerseInc::CExpressionBase& Node, const VerseInc::CExpressionBase& Other)
	{
		return Node.GetMappedVstNode().Member == Other.GetMappedVstNode().Member && Node.GetMappedVstNode().Id == Other.GetMappedVstNode().Id;
	};

	OutNode = -1;
	const VerseInc::CExpressionBase& Argument = *Invocation.GetArgument();
	if (!SetLocalsNotMade(Analysis, Argument))
	{
		return false;
	}
	if (IsMapped(Argument) && !IsAtPlace(Argument, Invocation))
	{
		return true;
	}
	const VerseInc::EAstNodeType ArgumentType = Argument.GetNodeType();
	if (!IsMapped(Argument) || (ArgumentType != VerseInc::EAstNodeType::Invoke_MakeTuple && ArgumentType != VerseInc::EAstNodeType::Flow_CodeBlock))
	{
		// TODO: an argument the legacy analyzer leaves as it is under the error (ReplaceNodeWithError, LSA:16576-16580) that
		// has no place, which is at that of the first node under it that has one, or is at the place of the call and no
		// tuple and no code block: with the first form that has one
		return false;
	}
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Element : static_cast<const VerseInc::CExprCompoundBase&>(Argument).GetSubExprs())
	{
		if (!IsMapped(*Element) || IsAtPlace(*Element, Invocation))
		{
			// TODO: an element of such an argument (LSA:16576-16580) with no place of its own, which is at the place of the
			// call too
			return false;
		}
	}
	OutNode = Analysis.Tree.AddAnalyzedNode(ArgumentType, GetSourceId(Analysis, Argument), true, TQueryHandle<FType>());
	return true;
}

PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
bool GetErrorDesc(const FAnalyzedExpression& Tree, int32 Node, uLang::CUTF8String& OutDesc)
{
	switch (Tree.Nodes[Node].GetNodeType())
	{
	case VerseInc::EAstNodeType::Error_:
		OutDesc = "error";
		return true;
	case VerseInc::EAstNodeType::Literal_Number:
		OutDesc = Tree.GetNumber(Node).bFloat ? "float literal" : "integer literal";
		return true;
	case VerseInc::EAstNodeType::Literal_Char:
		OutDesc = "char literal";
		return true;
	case VerseInc::EAstNodeType::Literal_String:
		OutDesc = "string literal";
		return true;
	case VerseInc::EAstNodeType::Identifier_Data:
	{
		const FDefinition& Data = *Tree.GetIdentifier(Node).Definition.Get();
		OutDesc = IsBuiltIn(Data) ? Data.BuiltIn.Get()->Name : Data.Name;
		return true;
	}
	case VerseInc::EAstNodeType::Identifier_Function:
		OutDesc = "function identifier";
		return true;
	case VerseInc::EAstNodeType::Invoke_Invocation:
		OutDesc = "invocation";
		return true;
	case VerseInc::EAstNodeType::Invoke_TupleElement:
		OutDesc = "tuple element access";
		return true;
	case VerseInc::EAstNodeType::Invoke_UnaryArithmetic:
		OutDesc = "unary negation";
		return true;
	case VerseInc::EAstNodeType::Invoke_BinaryArithmetic:
		switch (static_cast<VerseInc::CExprBinaryArithmetic::EOp>(Tree.GetInvocation(Node).Op))
		{
		case VerseInc::CExprBinaryArithmetic::EOp::Add:
			OutDesc = "binary addition";
			return true;
		case VerseInc::CExprBinaryArithmetic::EOp::Sub:
			OutDesc = "binary subtraction";
			return true;
		case VerseInc::CExprBinaryArithmetic::EOp::Mul:
			OutDesc = "binary multiplication";
			return true;
		case VerseInc::CExprBinaryArithmetic::EOp::Div:
			OutDesc = "binary division";
			return true;
		default:
			return false;
		}
	case VerseInc::EAstNodeType::Invoke_Comparison:
		OutDesc = uLang::CUTF8String("comparison operator '%s'", VerseInc::CExprComparison::OpAsCode(static_cast<VerseInc::CExprComparison::EOp>(Tree.GetInvocation(Node).Op)));
		return true;
	case VerseInc::EAstNodeType::Invoke_QueryValue:
		OutDesc = "postfix '?' operator";
		return true;
	case VerseInc::EAstNodeType::Invoke_MakeArray:
		OutDesc = "array value";
		return true;
	case VerseInc::EAstNodeType::Invoke_MakeMap:
		OutDesc = "map value";
		return true;
	case VerseInc::EAstNodeType::Invoke_MakeTuple:
		OutDesc = "tuple value";
		return true;
	case VerseInc::EAstNodeType::Invoke_ReferenceToValue:
		OutDesc = "convert reference to value";
		return true;
	case VerseInc::EAstNodeType::Flow_CodeBlock:
		OutDesc = "code block";
		return true;
	case VerseInc::EAstNodeType::Flow_If:
		OutDesc = "if";
		return true;
	case VerseInc::EAstNodeType::Flow_Loop:
		OutDesc = "loop";
		return true;
	case VerseInc::EAstNodeType::Flow_Break:
		OutDesc = "break";
		return true;
	case VerseInc::EAstNodeType::Flow_Return:
		OutDesc = "return";
		return true;
	case VerseInc::EAstNodeType::Flow_Defer:
		OutDesc = "defer";
		return true;
	case VerseInc::EAstNodeType::Flow_Iteration:
		OutDesc = "for";
		return true;
	case VerseInc::EAstNodeType::Flow_Let:
		OutDesc = "let";
		return true;
	case VerseInc::EAstNodeType::Definition_Data:
		OutDesc = "data definition";
		return true;
	case VerseInc::EAstNodeType::Definition_Function:
		OutDesc = "function definition";
		return true;
	case VerseInc::EAstNodeType::Definition:
		OutDesc = "definition";
		return true;
	case VerseInc::EAstNodeType::Assignment:
		OutDesc = "assignment";
		return true;
	case VerseInc::EAstNodeType::Identifier_OverloadedFunction:
		OutDesc = "overloaded function identifier";
		return true;
	case VerseInc::EAstNodeType::Identifier_Self:
		OutDesc = "'Self'";
		return true;
	case VerseInc::EAstNodeType::Identifier_Module:
		OutDesc = "module identifier";
		return true;
	case VerseInc::EAstNodeType::Identifier_ModuleAlias:
		OutDesc = "module alias identifier";
		return true;
	case VerseInc::EAstNodeType::Identifier_Enum:
		OutDesc = "enum type identifier";
		return true;
	case VerseInc::EAstNodeType::Identifier_Union:
		OutDesc = "union type identifier";
		return true;
	case VerseInc::EAstNodeType::Identifier_TypeAlias:
		OutDesc = "type alias identifier";
		return true;
	case VerseInc::EAstNodeType::Identifier_TypeVariable:
		OutDesc = "type variable identifier";
		return true;
	case VerseInc::EAstNodeType::Literal_Function:
		OutDesc = "function literal";
		return true;
	case VerseInc::EAstNodeType::Literal_Type:
		OutDesc = "type";
		return true;
	case VerseInc::EAstNodeType::Literal_Enum:
		OutDesc = "enumerator";
		return true;
	case VerseInc::EAstNodeType::Literal_UnionVariant:
		OutDesc = "union variant reference";
		return true;
	case VerseInc::EAstNodeType::Literal_Path:
		OutDesc = "path literal";
		return true;
	case VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation:
		OutDesc = "archetype constructor";
		return true;
	case VerseInc::EAstNodeType::Invoke_MakeOption:
		OutDesc = "option value constructor";
		return true;
	case VerseInc::EAstNodeType::Invoke_MakeUnion:
		OutDesc = "union construction";
		return true;
	case VerseInc::EAstNodeType::Invoke_UnionPayload:
		OutDesc = "union payload extract";
		return true;
	case VerseInc::EAstNodeType::Invoke_UnionTag:
		OutDesc = "union tag extract";
		return true;
	case VerseInc::EAstNodeType::Invoke_MakeRange:
		OutDesc = "range constructor";
		return true;
	case VerseInc::EAstNodeType::Invoke_Type:
		OutDesc = "type invocation";
		return true;
	case VerseInc::EAstNodeType::Invoke_ShortCircuitAnd:
		OutDesc = "logical '&&'";
		return true;
	case VerseInc::EAstNodeType::Invoke_ShortCircuitOr:
		OutDesc = "logical '||'";
		return true;
	case VerseInc::EAstNodeType::Invoke_LogicalNot:
		OutDesc = "logical 'not'";
		return true;
	case VerseInc::EAstNodeType::Invoke_PointerToReference:
		OutDesc = "pointer to reference";
		return true;
	case VerseInc::EAstNodeType::Invoke_Set:
		OutDesc = "set";
		return true;
	case VerseInc::EAstNodeType::Invoke_NewPointer:
		OutDesc = "pointer new";
		return true;
	case VerseInc::EAstNodeType::Invoke_ArrayFormer:
		OutDesc = "array type";
		return true;
	case VerseInc::EAstNodeType::Invoke_GeneratorFormer:
		OutDesc = "generator(..)";
		return true;
	case VerseInc::EAstNodeType::Invoke_MapFormer:
		OutDesc = "map type";
		return true;
	case VerseInc::EAstNodeType::Invoke_OptionFormer:
		OutDesc = "option type";
		return true;
	case VerseInc::EAstNodeType::Invoke_Subtype:
		// The constraints of the subtype are those of the types it denotes
		OutDesc = GetSubtypeErrorDesc(Tree.Nodes[Node].ResultType.Get()->As<FTypeType>()->NegativeType.Get()->As<FTypeType>()->Constraints);
		return true;
	case VerseInc::EAstNodeType::Invoke_TupleType:
		OutDesc = "tuple(..)";
		return true;
	case VerseInc::EAstNodeType::Invoke_Arrow:
		OutDesc = "function type";
		return true;
	case VerseInc::EAstNodeType::Concurrent_Sync:
		OutDesc = "sync{}";
		return true;
	case VerseInc::EAstNodeType::Concurrent_Race:
		OutDesc = "race{}";
		return true;
	case VerseInc::EAstNodeType::Concurrent_Rush:
		OutDesc = "rush{}";
		return true;
	case VerseInc::EAstNodeType::Concurrent_Branch:
		OutDesc = "branch";
		return true;
	case VerseInc::EAstNodeType::Concurrent_Spawn:
		OutDesc = "spawn";
		return true;
	case VerseInc::EAstNodeType::Flow_ProfileBlock:
		OutDesc = "profile";
		return true;
	case VerseInc::EAstNodeType::Flow_First:
		OutDesc = "first(:){}";
		return true;
	default:
		// TODO: every other class, as the code of a class (CExprIdentifierClass::GetErrorDesc) and `true` or `false` of a
		// CExprLogic
		return false;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// As AnalyzeTupleElement (LSA:16337-16410): `Tuple(0)`, of TupleNode, the analyzed callee of Invocation, a node of the
// tree whose type is a tuple or a reference to one. False if not handled.
static bool AnalyzeTupleElement(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, int32 TupleNode, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);

	// Ensure round brackets used. The element has the mapping of the invocation.
	if (Invocation._CallsiteBracketStyle != VerseInc::CExprInvocation::EBracketingStyle::Parentheses)
	{
		ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleFailure,
			"Tuple element access uses round brackets / parentheses `MyTuple(Idx)` rather than square `[]` or curly `{}` brackets.");

		// Continue to give additional context...
	}

	// Ensure argument index is integer literal
	int32 IndexNode = -1;
	if (!AnalyzeExpression(Analysis, *Invocation.GetArgument(), ExprCtx.WithResultIsUsed(Context.Execute(IntTypeQuery, FIntBound{}, FIntBound{})), IndexNode))
	{
		return false;
	}
	// The glitches are on the index (AppendGlitch, LSA:16367-16370, 16396-16399), which has no location with no mapping
	const VerseInc::CExpressionBase* IndexGlitchNode = Tree.Nodes[IndexNode].bMapped && Tree.FindVstNode(IndexNode) == nullptr ? Tree.GetSource(IndexNode) : nullptr;

	if (Tree.Nodes[IndexNode].GetNodeType() != VerseInc::EAstNodeType::Literal_Number || Tree.GetNumber(IndexNode).bFloat)
	{
		uLang::CUTF8String IndexDesc;
		if (IndexGlitchNode == nullptr || !GetErrorDesc(Tree, IndexNode, IndexDesc))
		{
			// TODO: an index with no mapping, or mapped to a Vst node no desugared node has
			return false;
		}
		ReportGlitch(Analysis.Glitches, *IndexGlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			uLang::CUTF8String("Tuple element access expected an integer literal and instead got %s.", IndexDesc.AsCString()));
		OutNode = Tree.AddTupleElement(GetSourceId(Analysis, Invocation), true, UnknownType, FAnalyzedTupleElement(), {TupleNode, IndexNode});
		return true;
	}

	// Ensure argument index is within range of element indexes
	const int64 ElemIdx = Tree.GetNumber(IndexNode).IntValue;

	// The tuple comes into this function as the invocation callee, already analyzed. If it's a reference type, insert a
	// ReferenceToValue conversion node, which has no mapping.
	TQueryHandle<FType> TupleExprType = Tree.Nodes[TupleNode].ResultType;
	if (const FReferenceType* TupleReferenceType = GetNormalType(Analysis, TupleExprType).Get()->As<FReferenceType>())
	{
		TupleExprType = TupleReferenceType->PositiveValueType;
		TupleNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_ReferenceToValue, Tree.Nodes[TupleNode].Source, false, TupleExprType, {TupleNode});
	}

	const TQueryHandle<FType> NormalTupleType = GetNormalType(Analysis, TupleExprType);
	const FTupleType& TupleType = *NormalTupleType.Get()->As<FTupleType>();
	const int32 NumElements = TupleType.Elements.Num();
	if (ElemIdx < 0 || ElemIdx >= NumElements)
	{
		const TQueryHandle<FType> PrintedTupleType = GetPrintedType(Analysis, NormalTupleType);
		if (PrintedTupleType.IsNullOrEmpty() || IndexGlitchNode == nullptr)
		{
			// TODO: the code of a type that is not handled (IsCodeNotHandled), and an index with no mapping, or mapped to a Vst node no desugared node has
			return false;
		}
		// As `%i` of the 64 bit index
		ReportGlitch(Analysis.Glitches, *IndexGlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_TupleElementIdxRange,
			uLang::CUTF8String("%s element access expected an integer literal within the range 0..%i and got %i.", AsCode(Context, *PrintedTupleType.Get()).AsCString(), NumElements,
				static_cast<int32>(ElemIdx)));
		OutNode = Tree.AddTupleElement(GetSourceId(Analysis, Invocation), true, UnknownType, FAnalyzedTupleElement{ElemIdx}, {TupleNode, IndexNode});
		return true;
	}

	// Replace Invocation with tuple element access
	OutNode = Tree.AddTupleElement(GetSourceId(Analysis, Invocation), true, TupleType.Elements[static_cast<int32>(ElemIdx)], FAnalyzedTupleElement{ElemIdx}, {TupleNode, IndexNode});
	return true;
}

// The unmapped tuple of CalledValueNode, analyzed already, and the argument of a call of a value that is no function (LSA:16621-16629, 17335-17387). False if not handled.
static bool AnalyzeCallOperatorArgument(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, int32 CalledValueNode, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	const VerseInc::CExpressionBase& Argument = *Invocation.GetArgument();
	if (Invocation.GetCallee()->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed)
	{
		// TODO: a callee that is a named value (GetFirstNamedIndex, LSA:17286, 17348)
		return false;
	}
	if (!ExprCtx.RequiredType.IsNullOrEmpty())
	{
		// A type is required of the tuple where the callee is one function: that of a map removal (GetRequiredTupleType,
		// LSA:17246, 17352)
		uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> Elements;
		Elements.Add(Invocation.GetCallee().AsRef());
		Elements.Add(Invocation.GetArgument());
		return AnalyzeTupleValueAfterFirst(Analysis, Elements, GetSourceId(Analysis, Invocation), false, ExprCtx, CalledValueNode, OutNode);
	}

	int32 ArgumentNode = -1;
	if (!AnalyzeExpression(Analysis, Argument, ExprCtx.WithResultIsUsed(TQueryHandle<FType>()), ArgumentNode))
	{
		return false;
	}

	// An error has the unknown type
	FTypeList ElementTypes;
	for (const int32 ElementNode : {CalledValueNode, ArgumentNode})
	{
		const TQueryHandle<FType> ElementType = Analysis.Tree.Nodes[ElementNode].ResultType;
		ElementTypes.Types.Add(ElementType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown)) : ElementType);
	}
	const int32 FirstNamedIndex = Argument.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed ? 1 : 2;
	const TQueryHandle<FType> TupleType = Context.Execute(TupleTypeQuery, MoveTemp(ElementTypes), FirstNamedIndex);
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, GetSourceId(Analysis, Invocation), false, TupleType, {CalledValueNode, ArgumentNode});
	return true;
}

// As IsAccessorFunctionAttributeClass of TryGetFunctionReturnTypeClass (LSA:10466-10481) of Callee, a node of the tree
// or -1: whether it is a function whose return type is the class of `getter(..)`, of `setter(..)` or of `remover(..)`
static bool IsAccessorFunctionAttribute(FExpressionAnalysis& Analysis, int32 Callee)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	if (Callee == -1 || Tree.Nodes[Callee].GetNodeType() != VerseInc::EAstNodeType::Identifier_Function)
	{
		return false;
	}
	const FFunctionType* FunctionType = GetNormalType(Analysis, Tree.Nodes[Callee].ResultType).Get()->As<FFunctionType>();
	const FClassType* ReturnClass = FunctionType != nullptr ? GetNormalType(Analysis, FunctionType->ReturnType).Get()->As<FClassType>() : nullptr;
	if (ReturnClass == nullptr || ReturnClass->Definition.BuiltIn.IsNullOrEmpty())
	{
		return false;
	}
	const FBuiltInAttributeClasses& Classes = Analysis.Context.Execute(BuiltInTableQuery).Get()->AttributeClasses;
	return ReturnClass->Definition.BuiltIn == Classes.GetterClass || ReturnClass->Definition.BuiltIn == Classes.SetterClass || ReturnClass->Definition.BuiltIn == Classes.RemoverClass;
}

// As AnalyzeInvocation (LSA:16482-17004). OperatorName: the function the node of an operator calls, which has no callee
// until the analysis gives it one. Null of a call, whose callee is written. An invocation with no mapping is the node of an
// operator, and Analysis.VstNode is not null.
static bool AnalyzeInvocationNode(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, const FOffsetString* OperatorName, const FExprCtx& ExprCtx,
	const FExprArgs& ExprArgs, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::EAstNodeType NodeType = Invocation.GetNodeType();

	if (OperatorName == nullptr && !Invocation.GetCallee())
	{
		// TODO: an invocation with no callee that is no operator
		return false;
	}

	// As FindMappedVstNode of the identifier that is made of the operator's name (LSA:24109-24119)
	const bool bMapped = IsMapped(Invocation);
	const VerseInc::CExpressionBase& OperatorPlace = bMapped ? static_cast<const VerseInc::CExpressionBase&>(Invocation) : *Analysis.VstNode;

	if (OperatorName == nullptr && IsTypeFormerName(*Context.GetQueryData<FCallWords>(), *Invocation.GetCallee()))
	{
		// `tuple(..)`, `subtype(..)` and `generator(..)`, and `castable_subtype(..)`, `concrete_subtype(..)` and
		// `castable_concrete_subtype(..)` where no definition has the name (LSA:16490-16531)
		const ETypeFormerCall TypeFormer = GetTypeFormerCall(Analysis, Invocation);
		if (TypeFormer == ETypeFormerCall::NotHandled)
		{
			// TODO: a word of a constrained subtype where no query looks the name up (GetTypeFormerCall, TypeExpressionQueries.h)
			return false;
		}
		if (TypeFormer != ETypeFormerCall::None)
		{
			return AnalyzeTypeFormerCall(Analysis, Invocation, TypeFormer, ExprCtx, OutNode);
		}
	}

	// Analyze the invocation's callee subexpression. The callee of a call that is an attribute is not called.
	// TODO: ErrSemantic_AmbiguousDefinition, "`..` already defined.", of a member an archetype names twice (LSA:19237): archetypes
	// TODO: ErrSemantic_ExpectedDefinition of a member an archetype names with no value (AnalyzeArchetypeDefinitionArgument): archetypes
	const bool bAttribute = ExprCtx.ResultContext == EResultContext::ResultIsUsedAsAttribute;
	const FExprCtx CalleeCtx = bAttribute ? ExprCtx.WithIsMapRemoval(false) : ExprCtx.WithIsMapRemoval(false).WithResultIsCalled().WithInReferenceableContext();
	FExprArgs CalleeArgs;
	if (ExprArgs.ArchetypeInstantiationContext == EArchetypeInstantiationContext::ArchetypeInstantiationArgument)
	{
		CalleeArgs.ArchetypeInstantiationContext = EArchetypeInstantiationContext::ConstructorInvocationCallee;
	}
	CalleeArgs.ReadWriteContext = EReadWriteContext::Partial;
	int32 CalleeNode = -1;
	FOverloadedCallee OverloadedCallee;
	if (OperatorName != nullptr ? !AnalyzeOperatorCallee(Analysis, OperatorPlace, *OperatorName, CalleeCtx, CalleeNode, OverloadedCallee)
			: !AnalyzeCallee(Analysis, *Invocation.GetCallee(), CalleeCtx, CalleeArgs, CalleeNode, OverloadedCallee))
	{
		return false;
	}

	if (CalleeNode != -1 && Tree.Nodes[CalleeNode].GetNodeType() == VerseInc::EAstNodeType::Literal_UnionVariant)
	{
		return AnalyzeUnionVariantType(Analysis, Invocation, CalleeNode, ExprCtx, OutNode);
	}

	FAnalyzedInvocation Analyzed;
	Analyzed.CallsiteBracketStyle = static_cast<uint8>(Invocation._CallsiteBracketStyle);
	Analyzed.Op = GetInvocationOp(Invocation);

	// A callee that means several functions, CExprIdentifierOverloadedFunction, is of the type `any`: it is no error, no
	// tuple, no type and no value to call (LSA:16576-16623, 16760-16765), and requires no type of the argument
	TQueryHandle<FType> ParamsType;

	// As OriginalCalleeType: null of a callee that means several functions. CalledValueNode: the callee that is no
	// function and became the first argument of `operator'()'`, a node of the tree, -1 if none did.
	TQueryHandle<FType> OriginalCalleeType;
	int32 CalledValueNode = -1;
	if (CalleeNode != -1)
	{
		const TQueryHandle<FType> CalleeType = Tree.Nodes[CalleeNode].ResultType;
		if (IsUnknownType(Analysis, CalleeType))
		{
			// An error has already been emitted. As ReplaceNodeWithError: the error has the invocation, whose argument is not analyzed.
			Analyzed.Callee = CalleeNode;
			if (!AddUnanalyzedArgument(Analysis, Invocation, Analyzed.Argument))
			{
				return false;
			}
			OutNode = Tree.AddInvocation(NodeType, GetSourceId(Analysis, Invocation), bMapped, TQueryHandle<FType>(), Analyzed);
			OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), OutNode);
			return true;
		}
		OriginalCalleeType = CalleeType;

		// Handle accessing a tuple element with Tuple(<int literal>).
		const FReferenceType* CalleeReferenceType = GetNormalType(Analysis, CalleeType).Get()->As<FReferenceType>();
		const TQueryHandle<FType> DecayedCalleeType = CalleeReferenceType != nullptr ? CalleeReferenceType->PositiveValueType : CalleeType;
		const TQueryHandle<FType> NormalDecayedCalleeType = GetNormalType(Analysis, DecayedCalleeType);
		const ETypeKind DecayedCalleeKind = NormalDecayedCalleeType.Get()->Kind;
		if (DecayedCalleeKind == ETypeKind::Tuple)
		{
			FTypeList AnyElements;
			const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
			const int32 NumAnyElements = NormalDecayedCalleeType.Get()->As<FTupleType>()->Elements.Num();
			for (int32 ElementIndex = 0; ElementIndex < NumAnyElements; ++ElementIndex)
			{
				AnyElements.Types.Add(AnyType);
			}
			const TQueryHandle<FType> TupleType = Context.Execute(TupleTypeQuery, MoveTemp(AnyElements), NumAnyElements);
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			switch (Constrain(Relation, DecayedCalleeType, TupleType))
			{
			case ESubtype::Yes:
				break;
			case ESubtype::No:
			{
				const TQueryHandle<FType> PrintedCalleeType = GetPrintedType(Analysis, CalleeType);
				if (PrintedCalleeType.IsNullOrEmpty() || !Tree.Nodes[CalleeNode].bMapped || Tree.FindVstNode(CalleeNode) != nullptr)
				{
					// TODO: the code of a type that is not handled (IsCodeNotHandled), and a callee whose mapping is not its own
					return false;
				}
				ReportGlitch(Analysis.Glitches, *Tree.GetSource(CalleeNode), VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
					uLang::CUTF8String("Tuple element access expects a value of type %s, but this tuple is an incompatible value of type %s.", AsCode(Context, *TupleType.Get()).AsCString(),
						AsCode(Context, *PrintedCalleeType.Get()).AsCString()));
				break;
			}
			case ESubtype::NotHandled:
			default:
				return false;
			}
			return AnalyzeTupleElement(Analysis, Invocation, CalleeNode, ExprCtx, OutNode);
		}

		// Handle invoking a type as a function to cast to it: <type>[<expr>]
		FTypeTypes CalleeTypes;
		if (!MaybeFunctionTypes(Analysis, DecayedCalleeType, CalleeTypes))
		{
			return false;
		}
		if (CalleeTypes.Tag == ETypeTypesTag::Type)
		{
			return AnalyzeInvokeType(Analysis, Invocation, CalleeNode, CalleeTypes.NegativeType, CalleeTypes.PositiveType, ExprCtx, OutNode);
		}

		if (DecayedCalleeKind != ETypeKind::Function)
		{
			// Transform non-function callee from <expr>[<args>] to operator'()'[<expr>, (args)]
			CalledValueNode = CalleeNode;
			CalleeNode = -1;
			if (ExprCtx.bIsMapRemoval)
			{
				// construct RemoveKey() callee intrinsic
				if (!AnalyzeMapRemovalCallee(Analysis, Invocation, CalledValueNode, DecayedCalleeType, CalleeNode))
				{
					return false;
				}
				if (CalleeNode == -1)
				{
					// As ReplaceNodeWithError: the error has the invocation, which has no callee, and whose argument is the
					// tuple of the value and of the argument, which is not analyzed
					TArray<int32, TInlineAllocator<2>> Elements;
					Elements.Add(CalledValueNode);
					int32 UnanalyzedArgument = -1;
					if (!AddUnanalyzedArgument(Analysis, Invocation, UnanalyzedArgument))
					{
						return false;
					}
					if (UnanalyzedArgument != -1)
					{
						Elements.Add(UnanalyzedArgument);
					}
					Analyzed.Argument = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, GetSourceId(Analysis, Invocation), false, TQueryHandle<FType>(), Elements);
					OutNode = Tree.AddInvocation(NodeType, GetSourceId(Analysis, Invocation), bMapped, TQueryHandle<FType>(), Analyzed);
					OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), OutNode);
					return true;
				}
				Analyzed.Callee = CalleeNode;
				ParamsType = GetNormalType(Analysis, Tree.Nodes[CalleeNode].ResultType).Get()->As<FFunctionType>()->ParamsType;

				// Removing a key from a map is not failable
				Analyzed.CallsiteBracketStyle = static_cast<uint8>(VerseInc::CExprInvocation::EBracketingStyle::Parentheses);
			}
			else
			{
				if (!AnalyzeOperatorCallee(Analysis, OperatorPlace, Context.GetQueryData<FOperatorNames>()->Call, ExprCtx.WithResultIsCalled(), CalleeNode, OverloadedCallee))
				{
					return false;
				}
				if (CalleeNode != -1)
				{
					// TODO: `operator'()'` that means one function (the callee made and analyzed at LSA:16743-16748): the built-in functions of the name are several
					return false;
				}
			}
		}
		else
		{
			// A `var` that is called is read (DecayReference, LSA:16751-16755)
			CalleeNode = DecayReference(Analysis, CalleeNode);
			Analyzed.Callee = CalleeNode;
			ParamsType = NormalDecayedCalleeType.Get()->As<FFunctionType>()->ParamsType;
		}
	}

	// ErrSemantic_ExpectedFunction (LSA:16762-16767) is of no callee: one that is no function is called through `operator'()'`
	const bool bOverloadedCallee = CalleeNode == -1;

	// Analyze the invocation's argument subexpression. An accessor attribute takes a function it does not call.
	int32 ArgumentNode = -1;
	{
		TGuardValue<bool> IsAnalyzingArgument(Analysis.bIsAnalyzingArgumentsInInvocation, true);
		const FExprCtx ArgumentCtx = ExprCtx.WithResultIsUsed(ParamsType)
			.WithAllowNonInvokedReferenceToOverloadedFunction(bAttribute && IsAccessorFunctionAttribute(Analysis, CalleeNode)).WithIsMapRemoval(false);
		if (CalledValueNode != -1 ? !AnalyzeCallOperatorArgument(Analysis, Invocation, CalledValueNode, ArgumentCtx, ArgumentNode)
				: !AnalyzeExpression(Analysis, *Invocation.GetArgument(), ArgumentCtx, ArgumentNode))
		{
			return false;
		}
	}
	Analyzed.Argument = ArgumentNode;

	// If the function type is overloaded, resolve the overload (LSA:16793-16814)
	if (bOverloadedCallee)
	{
		if (!ResolveOverloadedCallee(Analysis, Invocation, OverloadedCallee, ArgumentNode, CalleeNode))
		{
			return false;
		}
		if (CalleeNode == -1)
		{
			// As ReplaceNodeWithError: the error has the invocation, which has no callee
			OutNode = Tree.AddInvocation(NodeType, GetSourceId(Analysis, Invocation), bMapped, TQueryHandle<FType>(), Analyzed);
			OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), OutNode);
			return true;
		}
		Analyzed.Callee = CalleeNode;
		Analyzed.Argument = ArgumentNode;
	}
	else if (!UseExtensionArgument(Analysis, Invocation, Analyzed))
	{
		// The arguments of an extension method that is the one function the callee means (LSA:16960-16978): what is
		// reported between of the call reads neither the argument nor the context
		return false;
	}
	return AnalyzeFunctionCall(Analysis, Invocation, NodeType, Analyzed, CalledValueNode, OriginalCalleeType, ExprCtx, OutNode);
}

// As AnalyzeInvocationNode. An invocation the desugarer made with no mapping is the `+` between the parts of a string
// interpolation: the identifier of its operator is on the nearest node around it that has a mapping.
static bool AnalyzeInvocationImpl(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, const FOffsetString* OperatorName, const FExprCtx& ExprCtx,
	const FExprArgs& ExprArgs, int32& OutNode)
{
	if (IsMapped(Invocation))
	{
		return AnalyzeInvocationNode(Analysis, Invocation, OperatorName, ExprCtx, ExprArgs, OutNode);
	}
	if (OperatorName == nullptr || Analysis.VstNode == nullptr)
	{
		// TODO: a call the desugarer made with no mapping, and one with no node around it that has one
		return false;
	}

	const int32 NumGlitches = Analysis.Glitches.Glitches.Num();
	if (!AnalyzeInvocationNode(Analysis, Invocation, OperatorName, ExprCtx, ExprArgs, OutNode))
	{
		return false;
	}
	// What is reported under it is on a node that has a mapping
	for (int32 Index = NumGlitches; Index < Analysis.Glitches.Glitches.Num(); ++Index)
	{
		if (Analysis.Glitches.Glitches[Index].Node.Member.IsNullOrEmpty())
		{
			// TODO: what is reported of it: the legacy analyzer reports a node with no mapping at no location
			// (AppendGlitch, LSA:24165-24182)
			return false;
		}
	}
	return true;
}

bool AnalyzeFunctionCall(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Invocation, VerseInc::EAstNodeType NodeType, FAnalyzedInvocation Analyzed, int32 CalledValueNode,
	const TQueryHandle<FType>& OriginalCalleeType, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const int32 CalleeNode = Analyzed.Callee;
	const int32 ArgumentNode = Analyzed.Argument;
	const VerseInc::CExprInvocation::EBracketingStyle CallsiteBracketStyle = static_cast<VerseInc::CExprInvocation::EBracketingStyle>(Analyzed.CallsiteBracketStyle);
	const TQueryHandle<FType> CalleeType = Tree.Nodes[CalleeNode].ResultType;
	const TQueryHandle<FType> NormalCalleeType = GetNormalType(Analysis, CalleeType);
	const FFunctionType* FunctionType = NormalCalleeType.Get()->As<FFunctionType>();

	// TODO: a `<suspends>` RPC is called as a synchronous function (LSA:16823-16832): with the BPVerse dialect. The
	// identifier of one is not handled.

	// The result of a parametric class that is called is the type the class's identifier has in the scope (LSA:16835-16850)
	TQueryHandle<FType> ResultType;
	if (!GetInvocationResultType(Analysis, CalleeNode, FunctionType->ReturnType, ResultType))
	{
		return false;
	}
	Analyzed.ResolvedCalleeType = NormalCalleeType;
	OutNode = Tree.AddInvocation(NodeType, GetSourceId(Analysis, Invocation), IsMapped(Invocation), ResultType, Analyzed);

	if (!ValidateInitializerSelfType(Analysis, Invocation, CalleeNode, ArgumentNode))
	{
		return false;
	}

	if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceEffects(Analysis.UploadedAtFNVersion) && ExprCtx.ResultContext != EResultContext::ResultIsUsedAsType
		&& ExprCtx.ResultContext != EResultContext::ResultIsCalledAsMacro && FunctionType->Effects[EVerseEffect::Diverges]
		&& IsInDataOfNoControlScope(Analysis))
	{
		// Default initializers can only call total functions
		ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_CannotInitDataMemberWithSideEffect,
			"Divergent calls (calls that might not complete) cannot be used to define data-members.");
		OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), OutNode);
		return true;
	}

	// Does the invocation agree with if the function can fail? If the invocation is "undefined" then it's likely an operator
	// invocation, and we'll just conform to the function's signature
	FAllowedEffects AllowedEffects = ExprCtx.AllowedEffects;
	const bool bSquareBracketInvoke = CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets;
	if (CallsiteBracketStyle != VerseInc::CExprInvocation::EBracketingStyle::Undefined)
	{
		if (bSquareBracketInvoke && !FunctionType->Effects[EVerseEffect::Decides])
		{
			ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleFailure,
				"This call uses square brackets to call a function that does not have the 'decides' effect. "
				"Functions that may fail, which is indicated by the 'decides' effect, must be called with square brackets: 'Function[]', "
				"while functions that always succeed must be called with parentheses: 'Function()'.");
		}
		else if (!bSquareBracketInvoke && FunctionType->Effects[EVerseEffect::Decides])
		{
			ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleFailure,
				"This call uses parentheses to call a function that has the 'decides' effect. "
				"Functions that may fail, which is indicated by the 'decides' effect, must be called with square brackets, "
				"while functions that always succeed must be called with parentheses.");
			AllowedEffects.AddAllowedEffects(EVerseEffect::Decides);
		}
	}

	// If the invocation is the immediate child of a spawn, allow the suspends effect
	if (ExprCtx.ResultContext == EResultContext::ResultIsSpawned)
	{
		AllowedEffects.AddAllowedEffects(EVerseEffect::Suspends);
	}

	{
		// The description only appears in RequireEffects' diagnostics, which need an effect that isn't allowed
		uLang::CUTF8String InvocationDesc = "invocation calls a function that";
		FEffectSet Allowed;
		if (Tree.Nodes[CalleeNode].GetNodeType() == VerseInc::EAstNodeType::Identifier_Function && AllowedEffects.GetAllowedEffects(Allowed) && !Allowed.HasAll(FunctionType->Effects))
		{
			InvocationDesc = uLang::CUTF8String("invocation calls a function (`%s`) that", GetQualifiedName(*Tree.GetIdentifier(CalleeNode).Definition.Get()).AsCString());
		}
		if (!RequireEffects(Analysis, OutNode, FunctionType->Effects, AllowedEffects, InvocationDesc.AsCString()))
		{
			return false;
		}

		// A constructor function with no `dictates`, as a class: user code gets a reduced <predicts> feature set
		// (IsUserPredictsContext, LSA:8805-8808)
		if (Tree.Nodes[CalleeNode].GetNodeType() == VerseInc::EAstNodeType::Identifier_Function && !FunctionType->Effects[EVerseEffect::Dictates])
		{
			const TQueryHandle<FDefinition>& Function = Tree.GetIdentifier(CalleeNode).Definition;
			bool bConstructor = false;
			bool bDictatesAllowed = false;
			if (!IsConstructorFunction(Analysis, Function, bConstructor) || (bConstructor && !ExprCtx.AllowedEffects.Allows(EVerseEffect::Dictates, bDictatesAllowed)))
			{
				// TODO: a function whose attributes are not handled, and a context whose effects are not known
				return false;
			}
			if (bConstructor && !bDictatesAllowed && !CanAccessEpicInternal(Context, Analysis.Scope))
			{
				ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed,
					uLang::CUTF8String("Constructor `%s` cannot be called in a <predicts> context.", GetQualifiedName(*Function.Get()).AsCString()));
			}
		}
	}

	// Emit warnings for map lookups that typecheck but are guaranteed to fail at runtime (eg. map{0 => 1}["not an int"]).
	// The argument of a call of a map is the tuple of the map and the key.
	if (CalledValueNode != -1)
	{
		const FMapType* MapType = GetNormalType(Analysis, OriginalCalleeType).Get()->As<FMapType>();
		if (MapType != nullptr)
		{
			const int32 KeyArg = Tree.GetChildren(ArgumentNode)[1];
			const TQueryHandle<FType> KeyArgType = Tree.Nodes[KeyArg].ResultType;
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			const TQueryHandle<FType> KeyMeet = Meet(Relation, KeyArgType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown)) : KeyArgType, MapType->KeyType);
			if (KeyMeet.IsNullOrEmpty())
			{
				return false;
			}
			if (GetNormalType(Analysis, KeyMeet).Get()->Kind == ETypeKind::False)
			{
				if (!Tree.Nodes[KeyArg].bMapped || Tree.FindVstNode(KeyArg) != nullptr)
				{
					// TODO: the warning of a key whose mapping is not its own
					return false;
				}
				ReportGlitch(Analysis.Glitches, *Tree.GetSource(KeyArg), VerseLegacy::EDiagnostic::WarnSemantic_ContainerLookupAlwaysFails);
			}
		}
	}

	// Type check the invocation's argument subexpressions
	return ConstrainExpressionToType(Analysis, ArgumentNode, FunctionType->ParamsType, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument, "This function parameter expects",
		"this argument");
}

bool AnalyzeInvocation(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode)
{
	return AnalyzeInvocationImpl(Analysis, Invocation, nullptr, ExprCtx, ExprArgs, OutNode);
}

bool AnalyzeAssignOpCall(FExpressionAnalysis& Analysis, const VerseInc::CExprAssignment& Assignment, const uLang::CUTF8String& OperatorName, int32 Lhs, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeInvocation of the invocation that is made of the assignment, which has its mapping (LSA:23410-23432)
	FAnalyzedExpression& Tree = Analysis.Tree;

	if (!IsMapped(Assignment) || ExprCtx.ResultContext == EResultContext::ResultIsUsedAsAttribute)
	{
		// TODO: an assignment the desugarer made, whose glitches are on the nearest node around it that has a mapping, and
		// one that is an attribute, whose callee is not called (LSA:16537)
		return false;
	}

	// The callee is the identifier of the operator's name, which has no mapping
	int32 CalleeNode = -1;
	FOverloadedCallee OverloadedCallee;
	if (!AnalyzeOperatorCallee(Analysis, Assignment, OperatorName, ExprCtx.WithIsMapRemoval(false).WithResultIsCalled().WithInReferenceableContext(), CalleeNode, OverloadedCallee))
	{
		return false;
	}

	// TODO: bResultUsed, false of a result that is ignored (LSA:23418), which no invocation of the tree has
	FAnalyzedInvocation Analyzed;
	Analyzed.CallsiteBracketStyle = static_cast<uint8>(VerseInc::CExprInvocation::EBracketingStyle::Undefined);

	// A callee that means several functions requires no type of the argument
	TQueryHandle<FType> ParamsType;
	if (CalleeNode != -1)
	{
		const TQueryHandle<FType> CalleeType = Tree.Nodes[CalleeNode].ResultType;
		const FReferenceType* CalleeReferenceType = IsUnknownType(Analysis, CalleeType) ? nullptr : GetNormalType(Analysis, CalleeType).Get()->As<FReferenceType>();
		const FFunctionType* FunctionType = IsUnknownType(Analysis, CalleeType) ? nullptr
			: GetNormalType(Analysis, CalleeReferenceType != nullptr ? CalleeReferenceType->PositiveValueType : CalleeType).Get()->As<FFunctionType>();
		if (FunctionType == nullptr)
		{
			// TODO: an operator's name that means no function: an error, a tuple, a type or a value that is called
			// (LSA:16571-16748). The built-in functions of each name are in every scope.
			return false;
		}
		CalleeNode = DecayReference(Analysis, CalleeNode);
		Analyzed.Callee = CalleeNode;
		ParamsType = FunctionType->ParamsType;
	}
	const bool bOverloadedCallee = CalleeNode == -1;

	// Analyze the invocation's argument subexpression: the first element of the tuple is analyzed already
	{
		TGuardValue<bool> IsAnalyzingArgument(Analysis.bIsAnalyzingArgumentsInInvocation, true);
		// As the CExprMakeTuple of the left and the right side (LSA:23411-23423), which has the place of the assignment
		uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>> Elements;
		Elements.Add(Assignment.Lhs());
		Elements.Add(Assignment.Rhs());
		if (!AnalyzeTupleValueAfterFirst(Analysis, Elements, GetSourceId(Analysis, Assignment), true,
				ExprCtx.WithResultIsUsed(ParamsType).WithAllowNonInvokedReferenceToOverloadedFunction(false).WithIsMapRemoval(false), Lhs, Analyzed.Argument))
		{
			return false;
		}
	}

	// If the function type is overloaded, resolve the overload (LSA:16793-16814)
	if (bOverloadedCallee)
	{
		if (!ResolveOverloadedCallee(Analysis, Assignment, OverloadedCallee, Analyzed.Argument, CalleeNode))
		{
			return false;
		}
		if (CalleeNode == -1)
		{
			// As ReplaceNodeWithError: the error has the invocation, which has no callee
			OutNode = Tree.AddInvocation(VerseInc::EAstNodeType::Invoke_Invocation, GetSourceId(Analysis, Assignment), true, TQueryHandle<FType>(), Analyzed);
			OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), OutNode);
			return true;
		}
		Analyzed.Callee = CalleeNode;
	}
	return AnalyzeFunctionCall(Analysis, Assignment, VerseInc::EAstNodeType::Invoke_Invocation, Analyzed, -1, TQueryHandle<FType>(), ExprCtx, OutNode);
}

// The operators are calls of the built-in operator functions, chosen as the functions of any name are: `+`, `=` and `<>`
// with the function with a type variable each has among those of its name.

bool AnalyzeBinaryArithmetic(FExpressionAnalysis& Analysis, const VerseInc::CExprBinaryArithmetic& Arithmetic, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeBinaryArithmetic (LSA:17213-17221)
	const FOperatorNames& Names = *Analysis.Context.GetQueryData<FOperatorNames>();
	return AnalyzeInvocationImpl(Analysis, Arithmetic, &Names.Arithmetic[static_cast<int32>(Arithmetic.Op())], ExprCtx, FExprArgs(), OutNode);
}

bool AnalyzeComparison(FExpressionAnalysis& Analysis, const VerseInc::CExprComparison& Comparison, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeComparison (LSA:17123-17131)
	const FOperatorNames& Names = *Analysis.Context.GetQueryData<FOperatorNames>();
	return AnalyzeInvocationImpl(Analysis, Comparison, &Names.Comparison[static_cast<int32>(Comparison.Op())], ExprCtx, FExprArgs(), OutNode);
}

bool AnalyzeQueryValue(FExpressionAnalysis& Analysis, const VerseInc::CExprQueryValue& QueryValue, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeQueryValue (LSA:15586-15591): a call to the appropriate overloaded operator function
	return AnalyzeInvocationImpl(Analysis, QueryValue, &Analysis.Context.GetQueryData<FOperatorNames>()->Query, ExprCtx, FExprArgs(), OutNode);
}

bool AnalyzeMadeQueryValue(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& MappedNode, int32 Operand, const FExprCtx& ExprCtx, int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;

	// As the guard of _Context._VstNode (LSA:11573): the node has a mapping
	TGuardValue<const VerseInc::CExpressionBase*> VstNodeGuard(Analysis.VstNode, &MappedNode);

	if (ExprCtx.ResultContext == EResultContext::ResultIsUsedAsAttribute)
	{
		// TODO: a call that is an attribute (LSA:16537): attributes
		return false;
	}

	// As AnalyzeQueryValue and AnalyzeInvocation of the node (LSA:15586-15591, 16535-16814): its callee is the identifier
	// of `operator'?'`, and its argument is analyzed already
	const FExprCtx CalleeCtx = ExprCtx.WithIsMapRemoval(false).WithResultIsCalled().WithInReferenceableContext();
	int32 CalleeNode = -1;
	FOverloadedCallee OverloadedCallee;
	if (!AnalyzeOperatorCallee(Analysis, MappedNode, Analysis.Context.GetQueryData<FOperatorNames>()->Query, CalleeCtx, CalleeNode, OverloadedCallee))
	{
		return false;
	}
	if (CalleeNode != -1)
	{
		// TODO: `operator'?'` that means one function, or none: the built-in functions of the name are several
		return false;
	}

	FAnalyzedInvocation Analyzed;
	Analyzed.CallsiteBracketStyle = static_cast<uint8>(VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets);
	Analyzed.Argument = Operand;
	const VerseInc::EAstNodeType NodeType = VerseInc::EAstNodeType::Invoke_QueryValue;
	int32 Argument = Operand;
	if (!ResolveOverloadedCallee(Analysis, MappedNode, OverloadedCallee, Argument, CalleeNode))
	{
		return false;
	}
	if (CalleeNode == -1)
	{
		// As ReplaceNodeWithError: the error has the invocation, which has no callee
		OutNode = Tree.AddInvocation(NodeType, GetSourceId(Analysis, MappedNode), true, TQueryHandle<FType>(), Analyzed);
		OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), OutNode);
		return true;
	}
	Analyzed.Callee = CalleeNode;
	Analyzed.Argument = Argument;
	if (!AnalyzeFunctionCall(Analysis, MappedNode, NodeType, Analyzed, -1, TQueryHandle<FType>(), ExprCtx, OutNode))
	{
		return false;
	}
	if (!ExprCtx.bInReferenceableContext)
	{
		OutNode = DecayReference(Analysis, OutNode);
	}
	return true;
}

bool AnalyzeNegation(FExpressionAnalysis& Analysis, const VerseInc::CExprUnaryArithmetic& Arithmetic, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As the call of AnalyzeUnaryArithmetic (LSA:17169-17202)
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	if (!AnalyzeInvocationImpl(Analysis, Arithmetic, &Context.GetQueryData<FOperatorNames>()->Negate, ExprCtx, FExprArgs(), OutNode))
	{
		return false;
	}
	if (Tree.Nodes[OutNode].GetNodeType() != VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
	{
		return true;
	}

	// If we can prove the type has been constrained we know that the range of possible values is just [-OldMax, -OldMin]
	const auto Negate = [](const FIntBound& Bound) { return FIntBound{Bound.bFinite, -Bound.Value}; };
	const auto IsSafeToNegate = [](const FIntBound& Bound) { return !Bound.bFinite || Bound.Value != MIN_int64; };
	const FType& OperandType = *GetNormalType(Analysis, Tree.Nodes[Tree.GetInvocation(OutNode).Argument].ResultType).Get();
	if (const FIntType* OperandIntType = OperandType.As<FIntType>())
	{
		// This should work for any int but we don't have a way to negate the INT64_MIN right now
		if (IsSafeToNegate(OperandIntType->Min) && IsSafeToNegate(OperandIntType->Max))
		{
			Tree.Nodes[OutNode].ResultType = Context.Execute(IntTypeQuery, Negate(OperandIntType->Max), Negate(OperandIntType->Min));
		}
	}
	else if (const FFloatType* OperandFloatType = OperandType.As<FFloatType>())
	{
		const bool bIntrinsicFloatType = FMath::IsNaN(OperandFloatType->Max) && OperandFloatType->Min == -std::numeric_limits<double>::infinity();
		if (!bIntrinsicFloatType)
		{
			Tree.Nodes[OutNode].ResultType = Context.Execute(FloatTypeQuery, GetFloatTypeBound(-1 * OperandFloatType->Max), GetFloatTypeBound(-1 * OperandFloatType->Min));
		}
	}
	return true;
}
