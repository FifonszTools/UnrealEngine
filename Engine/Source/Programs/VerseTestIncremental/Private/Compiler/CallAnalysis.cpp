// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExpressionAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "NessCtti.h"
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
	// What a call of is a type: `tuple`, `subtype`, `castable_subtype`, `concrete_subtype`, `castable_concrete_subtype`, `generator`
	TArray<uLang::CUTF8String> TypeFormers;

	// The name of the package of the built-in definitions, as CSemanticProgram::Initialize gives it: `$BuiltIn`
	uLang::CUTF8String BuiltInPackage;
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
		const uLang::CUTF8String& PackageName = IsBuiltIn(Definition) ? Context.GetQueryData<FCallWords>()->BuiltInPackage : Definition.Scope.Get()->Package.Get()->Settings.Get()->Name;
		StringBuilder.Append("\n    ");
		StringBuilder.Append(uLang::CUTF8String("%s %s(%s) in package %s", ToString(EDefinitionKind::Function), GetQualifiedName(Definition).AsCString(), ParameterList.AsCString(),
			PackageName.AsCString()));
	}
	OutList = StringBuilder.MoveToString();
	return true;
}

// As ResolveOverloads (LSA:16049-16094). OutOverloads: each of FunctionOverloads with its type. OutResolvedOverloads: those
// of them whose parameters ArgumentsType matches. ContextNode: what is on the left of the dot of the callee, -1 if nothing
// is. A function with type variables is instantiated before it is matched, and each of the set has its own flow types.
// False if not handled.
static bool ResolveOverloads(FExpressionAnalysis& Analysis, const TArray<TQueryHandle<FDefinition>>& FunctionOverloads, int32 ContextNode, const TQueryHandle<FType>& ArgumentsType,
	TArray<FOverload>& OutOverloads, TArray<FOverload>& OutResolvedOverloads)
{
	// Gather the list of overloads that match the provided arguments
	for (const TQueryHandle<FDefinition>& OverloadedFunction : FunctionOverloads)
	{
		// The extension arguments are those of a function that is an extension method (LSA:16064-16072), and
		// InstantiateFunction answers for none
		FOverload Overload;
		Overload.Definition = OverloadedFunction;
		if (!InstantiateFunction(Analysis, OverloadedFunction, ContextNode, Overload.FunctionType, Overload.InstantiatedTypeVariables))
		{
			return false;
		}
		OutOverloads.Add(Overload);

		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		switch (Matches(Relation, ArgumentsType, Overload.FunctionType.Get()->ParamsType))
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

// The type of what CreateExtensionArgument and PrependImplicitSelfArgument make of a call (LSA:16424-16465): the tuple of
// the context of the callee, or else of Self, and the argument. Null where the callee has no context and the root no Self.
// False if not handled.
static bool GetExtensionArgumentsType(FExpressionAnalysis& Analysis, int32 CalleeContext, const TQueryHandle<FType>& ArgumentsType, TQueryHandle<FType>& OutType)
{
	IQueryContext& Context = Analysis.Context;

	FTypeList Elements;
	if (CalleeContext != -1)
	{
		// A reference is read already (ResolveIdentifierToDefinitions). An error has the unknown type.
		const TQueryHandle<FType> ContextType = Analysis.Tree.Nodes[CalleeContext].ResultType;
		Elements.Types.Add(ContextType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown)) : ContextType);
	}
	else if (!Analysis.Self.Identity.IsZero())
	{
		// As CExprSelf: the class
		const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Analysis.Project, Analysis.Self).Get();
		if (Declared.Kind != ETypeExpressionKind::IsType || GetNormalType(Declared.PositiveType).Get()->Kind != ETypeKind::Class)
		{
			// TODO: the class of a parametric type, and a class that is not handled (DeclaredTypeQuery)
			return false;
		}
		Elements.Types.Add(Declared.PositiveType);
	}
	else
	{
		OutType = TQueryHandle<FType>();
		return true;
	}

	// No element is named: a named argument is not handled
	Elements.Types.Add(ArgumentsType);
	OutType = Context.Execute(TupleTypeQuery, MoveTemp(Elements), 2);
	return true;
}

// As ResolveOverloadedCallee (LSA:16165-16333): the choice among the functions of OverloadedCallee by the type of Argument,
// a node of the tree. OutCallee: the identifier of the function that is chosen. -1 where none is: what the legacy analyzer
// reports of that is reported, and the call is an error. False if not handled.
static bool ResolveOverloadedCallee(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, const FOverloadedCallee& OverloadedCallee, int32 Argument, int32& OutCallee)
{
	IQueryContext& Context = Analysis.Context;
	OutCallee = -1;

	// "Qualifier (super:) cannot be used on overloaded functions" (LSA:16172-16176) is of no callee: a name with `(super:)`
	// means the one function being defined (AnalyzeIdentifier)

	// An error has the unknown type
	TQueryHandle<FType> ArgumentsType = Analysis.Tree.Nodes[Argument].ResultType;
	if (ArgumentsType.IsNullOrEmpty())
	{
		ArgumentsType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	}

	// Gather the list of overloads that match the provided arguments
	TArray<FOverload> Overloads;
	TArray<FOverload> ResolvedOverloads;
	if (!ResolveOverloads(Analysis, OverloadedCallee.FunctionOverloads, OverloadedCallee.Context, ArgumentsType, Overloads, ResolvedOverloads))
	{
		return false;
	}

	if (ResolvedOverloads.Num() == 1)
	{
		// If exactly one overload matched the provided arguments, replace the callee with the resolved function
		return ResolveOverloadedIdentifier(Analysis, OverloadedCallee, Invocation, ResolvedOverloads[0].Definition, ResolvedOverloads[0].FunctionType,
			ResolvedOverloads[0].InstantiatedTypeVariables, OutCallee);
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
	// (LSA:16237-16289). The functions of the set are no extension methods, so the name is the identifier's.
	const uLang::CUTF8String& Name = OverloadedCallee.Identifier.Name;
	TArray<TQueryHandle<FDefinition>> OutOfScopeFunctionOverloads;
	for (const TQueryHandle<FModuleMembers>& ModuleMembers : GetProjectModuleMembers(Context, Analysis.Project))
	{
		const FModuleMember* Member = FindMember(*ModuleMembers.Get(), Name);
		if (Member == nullptr)
		{
			continue;
		}
		for (const TArray<TQueryHandle<FDefinition>>* Definitions : {&Member->Declarations, &Member->BuiltInDefinitions})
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
	if (!ResolveOverloads(Analysis, OutOfScopeFunctionOverloads, -1, ArgumentsType, OutOfScopeOverloads, OutOfScopeResolvedOverloads) || !OutOfScopeResolvedOverloads.IsEmpty())
	{
		// TODO: "No overload of the function .. matches the provided arguments" with the hint of a `using` that would
		// find one (CreateGlitchForMissingUsing, LSA:16281-16288): with the hint of a missing `using`. Not handled also
		// where a function of the name in another module is not instantiated.
		return false;
	}

	// Produce an error if none of the overloads matched the provided arguments
	uLang::CUTF8String OverloadList;
	TQueryHandle<FType> ExtensionArgumentsType;
	if (!FormatOverloadList(Analysis, Overloads, OverloadList) || !GetExtensionArgumentsType(Analysis, OverloadedCallee.Context, ArgumentsType, ExtensionArgumentsType))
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

// The argument of a call whose callee is an error, which is not analyzed and stays under the invocation: a tuple at the
// place of the call is a node of the tree with no type. -1 of an argument with a place of its own, where no node is.
// False if not handled.
static bool AddUnanalyzedArgument(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, int32& OutNode)
{
	const auto IsAtPlace = [](const VerseInc::CExpressionBase& Node, const VerseInc::CExpressionBase& Other)
	{
		return Node.GetMappedVstNode().Member == Other.GetMappedVstNode().Member && Node.GetMappedVstNode().Id == Other.GetMappedVstNode().Id;
	};

	OutNode = -1;
	const VerseInc::CExpressionBase& Argument = *Invocation.GetArgument();
	if (IsMapped(Argument) && !IsAtPlace(Argument, Invocation))
	{
		return true;
	}
	if (!IsMapped(Argument) || Argument.GetNodeType() != VerseInc::EAstNodeType::Invoke_MakeTuple)
	{
		// TODO: an argument the legacy analyzer leaves as it is under the error (ReplaceNodeWithError, LSA:16576-16580) that
		// has no place, which is at that of the first node under it that has one, or is at the place of the call and no
		// tuple: with the first form that has one
		return false;
	}
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Element : static_cast<const VerseInc::CExprMakeTuple&>(Argument).GetSubExprs())
	{
		if (!IsMapped(*Element) || IsAtPlace(*Element, Invocation))
		{
			// TODO: an element of such an argument (LSA:16576-16580) with no place of its own, which is at the place of the
			// call too
			return false;
		}
	}
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, GetSourceId(Analysis, Argument), true, TQueryHandle<FType>());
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
	case VerseInc::EAstNodeType::Literal_Path:
		OutDesc = "path literal";
		return true;
	case VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation:
		OutDesc = "archetype constructor";
		return true;
	case VerseInc::EAstNodeType::Invoke_MakeOption:
		OutDesc = "option value constructor";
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
		OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_TupleElement, GetSourceId(Analysis, Invocation), true, UnknownType, {TupleNode, IndexNode});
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
		OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_TupleElement, GetSourceId(Analysis, Invocation), true, UnknownType, {TupleNode, IndexNode});
		return true;
	}

	// Replace Invocation with tuple element access
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_TupleElement, GetSourceId(Analysis, Invocation), true, TupleType.Elements[static_cast<int32>(ElemIdx)], {TupleNode, IndexNode});
	return true;
}

// The unmapped tuple of CalledValueNode, analyzed already, and the argument of a call of a value that is no function (LSA:16621-16629, 17335-17387). False if not handled.
static bool AnalyzeCallOperatorArgument(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, int32 CalledValueNode, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	const VerseInc::CExpressionBase& Argument = *Invocation.GetArgument();
	if (!ExprCtx.RequiredType.IsNullOrEmpty() || Invocation.GetCallee()->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeNamed)
	{
		// TODO: a required type of the tuple (GetRequiredTupleType, LSA:17246, 17352), and a callee that is a named value (GetFirstNamedIndex, LSA:17286, 17348)
		return false;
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

// As AnalyzeInvocation (LSA:16482-17004). OperatorName: the function the node of an operator calls, which has no callee
// until the analysis gives it one. Null of a call, whose callee is written.
static bool AnalyzeInvocationImpl(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, const uLang::CUTF8String* OperatorName, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::EAstNodeType NodeType = Invocation.GetNodeType();

	if ((OperatorName == nullptr && !Invocation.GetCallee()) || !IsMapped(Invocation))
	{
		// TODO: an invocation the desugarer made, whose glitches are on the nearest node around it that has a mapping
		return false;
	}

	if (OperatorName == nullptr && IsTypeFormerName(*Context.GetQueryData<FCallWords>(), *Invocation.GetCallee()))
	{
		// TODO: `tuple(..)`, `subtype(..)` and `generator(..)`, and `castable_subtype(..)`, `concrete_subtype(..)` and
		// `castable_concrete_subtype(..)` where no definition has the name (LSA:16490-16530): types as values
		return false;
	}
	if (ExprCtx.ResultContext == EResultContext::ResultIsUsedAsAttribute)
	{
		// TODO: a call that is an attribute, whose callee is not called and whose argument may name an overloaded function
		// (LSA:16537, 16775-16778): attributes
		return false;
	}

	// Analyze the invocation's callee subexpression.
	// TODO: the callee of the argument of an archetype (LSA:16545-16550): archetypes
	// TODO: ErrSemantic_AmbiguousDefinition, "`..` already defined.", of a member an archetype names twice (LSA:19237): archetypes
	// TODO: ErrSemantic_ExpectedDefinition of a member an archetype names with no value (AnalyzeArchetypeDefinitionArgument): archetypes
	const FExprCtx CalleeCtx = ExprCtx.WithIsMapRemoval(false).WithResultIsCalled().WithInReferenceableContext();
	FExprArgs CalleeArgs;
	CalleeArgs.ReadWriteContext = EReadWriteContext::Partial;
	int32 CalleeNode = -1;
	FOverloadedCallee OverloadedCallee;
	if (OperatorName != nullptr ? !AnalyzeOperatorCallee(Analysis, Invocation, *OperatorName, CalleeCtx, CalleeNode, OverloadedCallee)
			: !AnalyzeCallee(Analysis, *Invocation.GetCallee(), CalleeCtx, CalleeArgs, CalleeNode, OverloadedCallee))
	{
		return false;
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
			OutNode = Tree.AddInvocation(NodeType, GetSourceId(Analysis, Invocation), true, TQueryHandle<FType>(), Analyzed);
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
			AnyElements.Types.Init(Context.Execute(GlobalTypeQuery, ETypeKind::Any), NormalDecayedCalleeType.Get()->As<FTupleType>()->Elements.Num());
			const int32 NumAnyElements = AnyElements.Types.Num();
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
		if (DecayedCalleeKind == ETypeKind::TypeType || (DecayedCalleeKind != ETypeKind::Function && !IsNoSubtypeOfTypeKind(DecayedCalleeKind)))
		{
			// TODO: a type that is called is a cast (MaybeFunctionTypes, AnalyzeInvokeType, LSA:16601-16611): casts. A value
			// of a kind that is below `type` by the relation alone is one too, or else called as below (LSA:23575-23595).
			return false;
		}

		if (DecayedCalleeKind != ETypeKind::Function)
		{
			// Transform non-function callee from <expr>[<args>] to operator'()'[<expr>, (args)]
			if (ExprCtx.bIsMapRemoval)
			{
				// TODO: `set M[K] : false`, a call of RemoveKey with what it reports (LSA:16632-16738): map removal
				return false;
			}
			CalledValueNode = CalleeNode;
			CalleeNode = -1;
			if (!AnalyzeOperatorCallee(Analysis, Invocation, Context.GetQueryData<FOperatorNames>()->Call, ExprCtx.WithResultIsCalled(), CalleeNode, OverloadedCallee))
			{
				return false;
			}
			if (CalleeNode != -1)
			{
				// TODO: `operator'()'` that means one function (the callee made and analyzed at LSA:16743-16748): the built-in functions of the name are several
				return false;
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

	// Analyze the invocation's argument subexpression. No call that gets here is an attribute.
	int32 ArgumentNode = -1;
	{
		TGuardValue<bool> IsAnalyzingArgument(Analysis.bIsAnalyzingArgumentsInInvocation, true);
		const FExprCtx ArgumentCtx = ExprCtx.WithResultIsUsed(ParamsType)
			.WithAllowNonInvokedReferenceToOverloadedFunction(false).WithIsMapRemoval(false);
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
			OutNode = Tree.AddInvocation(NodeType, GetSourceId(Analysis, Invocation), true, TQueryHandle<FType>(), Analyzed);
			OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), OutNode);
			return true;
		}
		Analyzed.Callee = CalleeNode;
	}
	const TQueryHandle<FType> CalleeType = Tree.Nodes[CalleeNode].ResultType;
	const TQueryHandle<FType> NormalCalleeType = GetNormalType(Analysis, CalleeType);
	const FFunctionType* FunctionType = NormalCalleeType.Get()->As<FFunctionType>();

	// TODO: CreateExtensionArgument and PrependImplicitSelfArgument (LSA:16783-16788, 16964-16978), which are read where
	// the callee is an extension method: extension methods. The identifier of one is not handled.
	// TODO: a `<suspends>` RPC is called as a synchronous function (LSA:16823-16832): with the BPVerse dialect. The
	// identifier of one is not handled.

	// TODO: the result of a parametric class that is called is the type the class's identifier has in the scope
	// (LSA:16835-16850): with parametric types. The identifier of one is not handled.
	Analyzed.ResolvedCalleeType = NormalCalleeType;
	OutNode = Tree.AddInvocation(NodeType, GetSourceId(Analysis, Invocation), true, FunctionType->ReturnType, Analyzed);

	// ValidateInitializerSelfType (LSA:16852, 16135-16162) reports nothing: the identifier of `InitializerSelf` is not handled

	if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceEffects(Analysis.UploadedAtFNVersion) && ExprCtx.ResultContext != EResultContext::ResultIsUsedAsType
		&& ExprCtx.ResultContext != EResultContext::ResultIsCalledAsMacro && FunctionType->Effects[EVerseEffect::Diverges]
		&& Analysis.DataMembers.ContainsByPredicate(&EnclosingScopeIsNotControl))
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
	const bool bSquareBracketInvoke = Invocation._CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets;
	if (Invocation._CallsiteBracketStyle != VerseInc::CExprInvocation::EBracketingStyle::Undefined)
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

		// TODO: ErrSemantic_EffectNotAllowed of a constructor function with no `dictates` that is called where `dictates` is
		// not allowed, outside what can access `epic_internal` (IsUserPredictsContext, LSA:16948-16957): with archetypes. The
		// identifier of a constructor function is not handled.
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

bool AnalyzeInvocation(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, const FExprCtx& ExprCtx, int32& OutNode)
{
	return AnalyzeInvocationImpl(Analysis, Invocation, nullptr, ExprCtx, OutNode);
}

// The operators are calls of the built-in operator functions, chosen as the functions of any name are: `+`, `=` and `<>`
// with the function with a type variable each has among those of its name.
// TODO: `set X -= Y` and the other compound assignments, which call the operator functions of their names
// (AnalyzeAssignment): with assignment

bool AnalyzeBinaryArithmetic(FExpressionAnalysis& Analysis, const VerseInc::CExprBinaryArithmetic& Arithmetic, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeBinaryArithmetic (LSA:17213-17221)
	const FOperatorNames& Names = *Analysis.Context.GetQueryData<FOperatorNames>();
	return AnalyzeInvocationImpl(Analysis, Arithmetic, &Names.Arithmetic[static_cast<int32>(Arithmetic.Op())], ExprCtx, OutNode);
}

bool AnalyzeComparison(FExpressionAnalysis& Analysis, const VerseInc::CExprComparison& Comparison, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeComparison (LSA:17123-17131)
	const FOperatorNames& Names = *Analysis.Context.GetQueryData<FOperatorNames>();
	return AnalyzeInvocationImpl(Analysis, Comparison, &Names.Comparison[static_cast<int32>(Comparison.Op())], ExprCtx, OutNode);
}

bool AnalyzeQueryValue(FExpressionAnalysis& Analysis, const VerseInc::CExprQueryValue& QueryValue, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeQueryValue (LSA:15586-15591): a call to the appropriate overloaded operator function
	return AnalyzeInvocationImpl(Analysis, QueryValue, &Analysis.Context.GetQueryData<FOperatorNames>()->Query, ExprCtx, OutNode);
}

bool AnalyzeNegation(FExpressionAnalysis& Analysis, const VerseInc::CExprUnaryArithmetic& Arithmetic, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As the call of AnalyzeUnaryArithmetic (LSA:17169-17202)
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	if (!AnalyzeInvocationImpl(Analysis, Arithmetic, &Context.GetQueryData<FOperatorNames>()->Negate, ExprCtx, OutNode))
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
