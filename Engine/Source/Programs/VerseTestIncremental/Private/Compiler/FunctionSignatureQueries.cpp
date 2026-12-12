// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/FunctionSignatureQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8StringBuilder.h"

// 1 - initial version
// 2 - the types of the parameters and the return type are analyzed in the function's scope, where they see its type variables
// 3 - the type variables of a `where`
// 4 - a function with no return type whose body is a class: a parametric type
// 5 - the parameters are analyzed in the legacy compiler's order: a use of a `where` variable before its type constrains its bound.
//     Two type parameters of one name are not handled. A parameter has its definition's node; no constructor flag.
// 6 - a parametric type that may be used while its own body is analyzed is not handled
// 7 - a parametric type whose class macro ValidateMacroForm rejects is not handled
// 8 - the class of a parametric type has its name, as GetFunctionBodyMacroName
// 9 - names are looked up from the scope the function is written in, and the version is of that scope's package
// 10 - a function of a package with a compat constraint root is not handled
// 11 - a function in the body of a `module{..}`: its uses are looked for in the modules `module{..}` definitions make too
// 12 - the uses of a parametric type are followed a definition at a time, a member of a `module{..}` body by itself
// 13 - the parameters and type variables are the definitions of the function's scope, which the names in the signature are
//      looked up from; what the analysis knows of a type variable is found by its definition
// 14 - a function in a scope that a `using` that is not handled adds to is not handled
// 15 - a function or a parameter whose name has a qualifier has its signature: no lookup reads the qualifier of a definition
// 16 - the definitions a function's scope has of a name are asked for the scope's package
// 17 - the generated name of a parameter with no name is tested against generated names alone
// 18 - a method of a class, struct or interface has its signature, looked up from the function's scope in the class's, in the
//      class of a parametric type with the function's type variables; a method with no return type is not handled
// 19 - the named part of a parameter tuple starts after the last parameter with no name
static constexpr uint32 GFunctionSignatureAnalysisVersion = 19;

// 1 - initial version. What the query outputs is AnalyzeFunctionSignature's, whose changes are those of the version above.
// 2 - a method of a class, struct or interface is not handled
static constexpr uint32 GFunctionSignatureQueryVersion = 2;

// From the reserved symbols of the legacy compiler, and as GenerateUnnamedParamName and CIntrinsicSymbols::Initialize of it
static FFunctionSignatureWords MakeFunctionSignatureWords()
{
	using VerseLegacy::EReservedSymbol;
	using VerseLegacy::GetReservedSymbol;

	FFunctionSignatureWords Words;
	Words.ClosedClass = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Closed));
	Words.ConstructorClass = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Constructor));
	Words.TypeMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Type));
	for (const EReservedSymbol Symbol : {EReservedSymbol::Class, EReservedSymbol::Struct, EReservedSymbol::Interface})
	{
		Words.ClassMacros.Add(uLang::CUTF8String(GetReservedSymbol(Symbol)));
	}
	Words.UnnamedParameter = "__unnamed_parameter";
	for (const char* Operator : {"operator'()'", "operator'?'", "prefix'-'"})
	{
		Words.ImplicitOperators.Add(Operator);
	}
	for (const char* Prefix : {"operator'.", "operator'array.", "operator'map."})
	{
		Words.FieldOperatorPrefixes.Add(Prefix);
	}
	Words.FieldOperatorSuffix = "'";

	return Words;
}

uLang::CUTF8String GetFunctionBodyMacroName(const uLang::CUTF8String& FunctionName, const TArray<FFunctionParam>& Params)
{
	uLang::CUTF8StringBuilder Builder;
	Builder.Append(FunctionName);
	Builder.Append('(');
	const char* Separator = "";
	for (const FFunctionParam& Param : Params)
	{
		Builder.Append(Separator);
		Builder.Append(Param.ImplicitParam.IsNullOrEmpty() ? Param.Name : Param.ImplicitParam.Get()->Name);
		Separator = ",";
	}
	Builder.Append(')');
	return Builder.MoveToString();
}

void AddFunctionSignatureAnalysis(FQueryRegistration& Registration)
{
	Registration.AddVersion(GFunctionSignatureAnalysisVersion)
		.AddData(MakeFunctionSignatureWords());
}

static void RegisterFunctionSignatureQueries(IQuerySession& Session)
{
	AddTypeExpressionAnalysis(Session.RegisterQuery(&FunctionSignatureQuery, "FunctionSignatureQuery").AddVersion(GFunctionSignatureQueryVersion));
}
static const FQueryRegistrar GFunctionSignatureQueriesRegistrar(&RegisterFunctionSignatureQueries);

// A type variable of a function under the node the running query is of
struct FFunctionTypeVariableKey
{
	// Of the function's definition
	VerseInc::SAstNodeId Function;

	uLang::CUTF8String Name;
};
NESS_REFLECT_STRUCT(, FFunctionTypeVariableKey, void, Function, Name);

namespace
{
// As SParamType of the legacy compiler
struct FParamType
{
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;
};

// As SDefinitionElementAnalysis of the legacy compiler, of a parameter
struct FParamElement
{
	const VerseInc::CExprIdentifierUnresolved* Identifier = nullptr;

	// Of a parameter that is a function, `G(:int):int`
	const VerseInc::CExprInvocation* Invocation = nullptr;
};

// As HasAttributeClassHack of the legacy compiler
bool HasAttributeClassHack(const VerseInc::CExpressionBase& Attributed, const uLang::CUTF8String& ClassName)
{
	for (const VerseInc::SAttribute& Attribute : Attributed._Attributes)
	{
		if (IsAttributeHack(Attribute, ClassName))
		{
			return true;
		}
	}
	return false;
}

// The number of identifiers of Name under Node and in the attributes there
int32 CountIdentifiers(const VerseInc::CAstNode& Node, const uLang::CUTF8String& Name)
{
	int32 Count = 0;
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
		&& uLang::CUTF8String(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText()) == Name)
	{
		++Count;
	}
	if (const VerseInc::CExpressionBase* Expression = Node.AsExpression())
	{
		for (const VerseInc::SAttribute& Attribute : Expression->_Attributes)
		{
			Count += CountIdentifiers(*Attribute._Expression, Name);
		}
	}
	Node.VisitChildrenLambda([&Count, &Name](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		Count += CountIdentifiers(Child, Name);
	});
	return Count;
}

// Adds the name of each identifier under Node and in the attributes there, once
static void AddIdentifierNames(const VerseInc::CAstNode& Node, TArray<uLang::CUTF8String>& OutNames)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		OutNames.AddUnique(uLang::CUTF8String(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText()));
	}
	if (const VerseInc::CExpressionBase* Expression = Node.AsExpression())
	{
		for (const VerseInc::SAttribute& Attribute : Expression->_Attributes)
		{
			AddIdentifierNames(*Attribute._Expression, OutNames);
		}
	}
	Node.VisitChildrenLambda([&OutNames](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		AddIdentifierNames(Child, OutNames);
	});
}

// What AnalyzeFunctionDefinition and its type task do to make a function's signature
struct FSignatureAnalysis
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;

	// Where the function's definition is
	const FTypeExpressionScope& Scope;

	const VerseInc::CExprDefinition& DefinitionAst;

	// Null of the function of a `type{..}`
	const TQueryHandle<FDefinition>& Declaration;

	const FFunctionSignatureWords& Words;
	const FBuiltInTable& Table;
	FFunctionSignature& Result;

	// What is known of the function's definitions. Its type variables are those of each `where`, then those of the explicit type
	// parameters (SParamsInfo::_ImplicitParams).
	FFunctionState& State;

	// The parameters and type variables the function's scope has
	TQueryHandle<FFunctionMembers> Members;

	// Of the type variables of each `where`, which are the first of State
	TArray<TOutputHandle<FTypeVariableType>> ImplicitParamOutputs;

	// As SParamsInfo::_ExplicitIndex and _ImplicitIndex: which parameter, and which type variable of a `where`, is next
	int32 ExplicitIndex = 0;
	int32 ImplicitIndex = 0;

	// As CScope::_NextUniqueSymbolId of the function
	uint64 NextUniqueSymbolId = 0;

	// Of the definition's left side (TryAnalyzeDefinitionLhs)
	const VerseInc::CExprInvocation* InvocationAst = nullptr;
	const VerseInc::CExprIdentifierUnresolved* IdentifierAst = nullptr;

	// `(Lhs).Name(Rhs)`: the two, else empty
	TArray<const VerseInc::CExpressionBase*> ExtensionParams;

	// No return type and no `<constructor>`
	bool bParametricType = false;

	FEffectSet Effects;
	bool bClosed = false;

	// The function's scope, with what is known of its definitions
	FTypeExpressionScope GetTypeScope()
	{
		return Scope.MakeFunctionScope(State);
	}

	// As GenerateUnnamedParamName
	uLang::CUTF8String GenerateUnnamedParamName()
	{
		// As GenerateUniqueName: until nothing the function's scope sees has the name. The name is a generated symbol
		// (CSymbolTable::AddChecked with bIsGenerated), which is no symbol of an identifier of the source that has its text: a
		// definition the source names so is not found. Of generated names the scope sees those of the parameters of the
		// function and of each function around it.
		for (;;)
		{
			const uLang::CUTF8String Name("__dupe_%s_%llu", Words.UnnamedParameter.AsCString(), static_cast<unsigned long long>(NextUniqueSymbolId++));
			bool bGenerated = false;
			for (const FFunctionState* Function = &State; Function != nullptr && !bGenerated; Function = Function->Enclosing)
			{
				bGenerated = Function->GeneratedNames.Contains(Name);
			}
			if (!bGenerated)
			{
				State.GeneratedNames.Add(Name);
				return Name;
			}
		}
	}

	TOutputHandle<FTypeVariableType> CreateTypeVariableHandle(const uLang::CUTF8String& Name)
	{
		return Context.CreateHandle<FTypeVariableType>(FFunctionTypeVariableKey{MakeAstNodeRef(Scope.Root, DefinitionAst).Id, Name});
	}

	// The definition the function's scope has of ParamAst. Null if it has none: a parameter with no name.
	TQueryHandle<FDefinition> FindDefinition(const SAstNodeRef& ParamAst) const
	{
		for (const FFunctionMember& Member : Members.Get()->Members)
		{
			if (Member.Node.Hash == ParamAst.Id.Hash)
			{
				return Member.Definition;
			}
		}
		return TQueryHandle<FDefinition>();
	}

	// How many definitions of the name the function and the functions it is in the signature of have
	int32 CountFunctionDefinitions(const uLang::CUTF8String& Name)
	{
		int32 Count = 0;
		for (TQueryHandle<FScope> FunctionScope = State.Scope; FunctionScope.Get()->Kind == EScopeKind::Function; FunctionScope = FunctionScope.Get()->Parent)
		{
			// For the scope's package, as RequireUnambiguousDefinition (LSA:4911)
			Count += Context.Execute(ScopeDefinitionsQuery, FunctionScope, Name, FQualifier(), FunctionScope.Get()->Package).Get()->Definitions.Num();
		}
		return Count;
	}

	// As TryAnalyzeDefinitionLhs for a parameter. False if not handled.
	bool AnalyzeParamElement(const VerseInc::CExprDefinition& ParamAst, FParamElement& OutElement)
	{
		const VerseInc::CExpressionBase* Element = ParamAst.Element().Get();
		if (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Live)
		{
			// TODO: ErrSemantic_Unimplemented, "mutable parameters are not yet implemented" (CreateExplicitParamDataDefinition), and a live parameter
			return false;
		}
		if (Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			OutElement.Invocation = static_cast<const VerseInc::CExprInvocation*>(Element);
			if (OutElement.Invocation->_CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets)
			{
				// TODO: ErrSemantic_SquareBracketFuncDefsDisallowed
				return false;
			}
			Element = OutElement.Invocation->GetCallee().Get();
		}
		if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// TODO: ErrSemantic_MalformedParameter (CreateExplicitParamDataDefinition)
			return false;
		}
		OutElement.Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved*>(Element);
		if (OutElement.Identifier->Context())
		{
			// TODO: a parameter with a context (TryAnalyzeDefinitionLhs)
			return false;
		}

		// TODO: the checks of a qualifier of the parameter's name, which is kept on the definition and which no lookup reads
		// (AnalyzeDefinitionQualifier, LSA:20839-20849; VerifyQualificationIsOk, LSA:20924-20994)
		if (OutElement.Identifier->HasAttributes() || ParamAst.HasAttributes())
		{
			// TODO: ErrSemantic_InvalidAttributeScope, "Attributes are not allowed on parameters."
			return false;
		}
		return true;
	}

	// As CreateExplicitParamDataDefinition. bFunction: the parameter is the function's, not one of a parameter that is a function.
	// False if not handled.
	bool CreateExplicitParamDataDefinition(const VerseInc::CExprDefinition& ParamAst, bool bFunction)
	{
		FFunctionParam Param;
		if (!ParamAst.Element())
		{
			// TODO: ErrSemantic_NamedMustFollowNamed if a named one is before it
			if (bFunction)
			{
				Param.Name = GenerateUnnamedParamName();
			}
		}
		else
		{
			FParamElement Element;
			if (!AnalyzeParamElement(ParamAst, Element))
			{
				return false;
			}

			// TODO: ErrSemantic_NamedMustFollowNamed for one with no `?` after one with it,
			// and ErrSemantic_DefaultMustBeNamed for a default with no `?`, which is then taken as named

			if (Element.Invocation != nullptr && !AddParamDefinitionsFromExpression(*Element.Invocation->GetArgument(), false))
			{
				return false;
			}

			// TODO: ValidateDefinitionIdentifier. A second definition of the name is reported later (RequireUnambiguousDefinition)
			// and changes no type here: a use of the name is what is not handled (AnalyzeTypeIdentifier).
			Param.Name = uLang::CUTF8String(Element.Identifier->_Symbol.GetText());
			Param.bNamed = ParamAst.IsNamed() || ParamAst.Value();
			Param.Node = MakeAstNodeRef(Scope.Root, ParamAst);
		}

		if (bFunction)
		{
			Result.Params.Add(MoveTemp(Param));
		}
		return true;
	}

	// As CreateImplicitParamTypeVariable. False if not handled.
	bool CreateImplicitParamTypeVariable(const VerseInc::CExpressionBase& ParamAst)
	{
		if (ParamAst.GetNodeType() != VerseInc::EAstNodeType::Definition)
		{
			// TODO: ErrSemantic_MalformedImplicitParameter, "Implicit parameter is malformed."
			return false;
		}

		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(ParamAst);
		FParamElement Element;
		if (!Definition.Element() || !AnalyzeParamElement(Definition, Element) || Element.Invocation != nullptr || Definition.Value() || !Definition.ValueDomain())
		{
			// TODO: one with no name, which gets a generated one; ErrSemantic_MalformedParameter; ErrSemantic_DefaultMustBeNamed for a default;
			// ErrSemantic_Unsupported for a mutable or live one and for one that is a function; ErrSemantic_MalformedImplicitParameter for no type
			return false;
		}

		const uLang::CUTF8String Name(Element.Identifier->_Symbol.GetText());
		if (CountFunctionDefinitions(Name) > 1)
		{
			// TODO: RequireUnambiguousDefinition, "implicit parameter type variable". Two variables of one function with one name
			// would also be two handles with one key.
			return false;
		}

		// As CreateFlowTypes: nothing has flowed into either bound. The handle is filled in when the bounds are known.
		const TOutputHandle<FTypeVariableType> Output = CreateTypeVariableHandle(Name);
		FFunctionTypeVariable TypeVariable;
		TypeVariable.Definition = FindDefinition(MakeAstNodeRef(Scope.Root, Definition));
		check(!TypeVariable.Definition.Identity.IsZero());
		TypeVariable.Name = Name;
		TypeVariable.Variable = Output;
		TypeVariable.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
		TypeVariable.PositiveType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
		State.TypeVariables.Add(MoveTemp(TypeVariable));
		ImplicitParamOutputs.Add(Output);
		return true;
	}

	// As AddParamDefinitionsFromExpression: the definitions of the parameters, before any has a type. False if not handled.
	bool AddParamDefinitionsFromExpression(const VerseInc::CExpressionBase& ParamAst, bool bFunction)
	{
		if (ParamAst.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
		{
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(ParamAst).GetSubExprs())
			{
				if (!AddParamDefinitionsFromExpression(*SubExpr, bFunction))
				{
					return false;
				}
			}
			return true;
		}
		if (ParamAst.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			return CreateExplicitParamDataDefinition(static_cast<const VerseInc::CExprDefinition&>(ParamAst), bFunction);
		}
		if (ParamAst.GetNodeType() == VerseInc::EAstNodeType::Definition_Where && bFunction)
		{
			const VerseInc::CExprWhere& Where = static_cast<const VerseInc::CExprWhere&>(ParamAst);
			if (!AddParamDefinitionsFromExpression(*Where.Lhs(), bFunction))
			{
				return false;
			}
			for (const uLang::TSPtr<VerseInc::CExpressionBase>& Rhs : Where.Rhs())
			{
				if (!CreateImplicitParamTypeVariable(*Rhs))
				{
					return false;
				}
			}
			return true;
		}

		// TODO: ErrSemantic_Unimplemented, "Higher-rank types aren't yet implemented", for a `where` in a parameter that is a function,
		// and ErrSemantic_MalformedParameter for anything else
		return false;
	}

	// The types an expression in type position in the function's scope denotes. False if not handled.
	bool AnalyzeType(const VerseInc::CExpressionBase& TypeAst, FParamType& OutType)
	{
		FTypeExpression TypeExpression;
		AnalyzeTypeExpression(Context, Project, GetTypeScope(), TypeAst, TypeExpression);
		if (TypeExpression.Kind != ETypeExpressionKind::IsType)
		{
			// TODO: not handled, or not a type: the unknown type (GetTypeTypes)
			return false;
		}
		OutType.NegativeType = TypeExpression.NegativeType;
		OutType.PositiveType = TypeExpression.PositiveType;
		return true;
	}

	// As AnalyzeImplicitParam: the bounds of the next type variable of a `where`. False if not handled.
	bool AnalyzeImplicitParam(const VerseInc::CExprDefinition& ParamAst)
	{
		const int32 ParamOffset = ImplicitIndex++;

		FParamType ParamType;
		if (!AnalyzeType(*ParamAst.ValueDomain(), ParamType))
		{
			return false;
		}
		if (AsTypeType(&State, ParamType.NegativeType) == nullptr || AsTypeType(&State, ParamType.PositiveType) == nullptr)
		{
			// TODO: ErrSemantic_Unimplemented, "Implicit parameters of non-`type` and non-`subtype` type aren't yet implemented."
			return false;
		}

		// As Constrain of the positive bound to the negative type, and of the positive type to the negative bound: each flows over
		// the flow edge into the other bound (MergeNegativeChild and MergePositiveChild in ConstrainImpl, which meet and join).
		// TODO: ErrSemantic_IncompatibleArgument if either cannot be constrained
		FFunctionTypeVariable& TypeVariable = State.TypeVariables[ParamOffset];
		FTypeVariableType Variable;
		Variable.Name = TypeVariable.Name;
		Variable.NegativeType = MeetImpl(Context, &State, TypeVariable.NegativeType, ParamType.NegativeType);
		Variable.PositiveType = JoinImpl(&State, TypeVariable.PositiveType, ParamType.PositiveType);
		if (Variable.NegativeType.Identity.IsZero() || Variable.PositiveType.Identity.IsZero())
		{
			// TODO: the cases MeetImpl and JoinImpl do not have
			return false;
		}

		// The bounds are known from here (TypeVariableBound)
		ImplicitParamOutputs[ParamOffset].Finalize(MoveTemp(Variable));
		TypeVariable.NegativeType = TQueryHandle<FType>();
		TypeVariable.PositiveType = TQueryHandle<FType>();
		return true;
	}

	// Fills in the type variables of a `where` whose type was not reached, so that no handle is left with no content
	void FinalizeImplicitParams()
	{
		for (int32 ParamOffset = 0; ParamOffset < ImplicitParamOutputs.Num(); ++ParamOffset)
		{
			FFunctionTypeVariable& TypeVariable = State.TypeVariables[ParamOffset];
			if (!TypeVariable.NegativeType.Identity.IsZero())
			{
				FTypeVariableType Variable;
				Variable.Name = TypeVariable.Name;
				Variable.NegativeType = TypeVariable.NegativeType;
				Variable.PositiveType = TypeVariable.PositiveType;
				ImplicitParamOutputs[ParamOffset].Finalize(MoveTemp(Variable));
				TypeVariable.NegativeType = TQueryHandle<FType>();
				TypeVariable.PositiveType = TQueryHandle<FType>();
			}
		}
	}

	// As AnalyzeParam of a CExprMakeTuple. False if not handled.
	bool AnalyzeParamTuple(TConstArrayView<const VerseInc::CExpressionBase*> SubExprs, bool bFunction, FParamType& OutType)
	{
		FTypeList NegativeElementTypes;
		FTypeList PositiveElementTypes;
		int32 FirstNamedIndex = SubExprs.Num();
		for (int32 SubExprIndex = 0; SubExprIndex < SubExprs.Num(); ++SubExprIndex)
		{
			FParamType ElementType;
			if (!AnalyzeParamExpression(*SubExprs[SubExprIndex], bFunction, ElementType))
			{
				return false;
			}
			NegativeElementTypes.Types.Add(ElementType.NegativeType);
			PositiveElementTypes.Types.Add(ElementType.PositiveType);

			const bool bNamed = FindUnknownBound(&State, ElementType.PositiveType) == nullptr && ElementType.PositiveType.Get()->Kind == ETypeKind::Named;
			if (bNamed)
			{
				if (FirstNamedIndex == SubExprs.Num())
				{
					FirstNamedIndex = SubExprIndex;
				}
			}
			else
			{
				// A parameter with no name after a named one, which is an error: those before it are positional
				FirstNamedIndex = SubExprs.Num();
			}
		}
		OutType.NegativeType = Context.Execute(TupleTypeQuery, MoveTemp(NegativeElementTypes), FirstNamedIndex);
		OutType.PositiveType = Context.Execute(TupleTypeQuery, MoveTemp(PositiveElementTypes), FirstNamedIndex);
		return true;
	}

	// As AnalyzeParam of a CExprWhere: the parameters, then the type of each type variable. False if not handled.
	bool AnalyzeParamWhere(const VerseInc::CExprWhere& ParamAst, FParamType& OutType)
	{
		if (!AnalyzeParamExpression(*ParamAst.Lhs(), true, OutType))
		{
			return false;
		}
		for (const uLang::TSPtr<VerseInc::CExpressionBase>& ImplicitParam : ParamAst.Rhs())
		{
			if (!AnalyzeImplicitParam(static_cast<const VerseInc::CExprDefinition&>(*ImplicitParam)))
			{
				return false;
			}
		}
		return true;
	}

	// The type variables `t` and `u` of an explicit type parameter `t:type`, whose type is then `type(u, u)` (AnalyzeParam).
	// False if not handled.
	bool CreateExplicitTypeVariables(int32 ParamIndex, FParamType& ParamType)
	{
		const uLang::CUTF8String TypeVariableName = Result.Params[ParamIndex].Name;
		if (Context.Execute(ScopeDefinitionsQuery, State.Scope, TypeVariableName, FQualifier(), State.Scope.Get()->Package).Get()->Definitions.Num() > 1)
		{
			// TODO: the legacy compiler makes a second definition of the name and reports it later (RequireUnambiguousDefinition,
			// ErrSemantic_AmbiguousDefinition). Two type variables of one name would be two handles with one key here.
			return false;
		}

		// Each variable names the other, so both have a handle before either is filled in
		const uLang::CUTF8String NegativeTypeVariableName = GenerateUnnamedParamName();
		const TOutputHandle<FTypeVariableType> TypeVariableOutput = CreateTypeVariableHandle(TypeVariableName);
		const TOutputHandle<FTypeVariableType> NegativeTypeVariableOutput = CreateTypeVariableHandle(NegativeTypeVariableName);
		const TQueryHandle<FTypeVariableType> TypeVariable = TypeVariableOutput;
		const TQueryHandle<FTypeVariableType> NegativeTypeVariable = NegativeTypeVariableOutput;
		const TQueryHandle<FType> TypeVariableType = TypeVariable;
		const TQueryHandle<FType> NegativeTypeVariableType = NegativeTypeVariable;

		const TQueryHandle<FType> NegativeNormalType = GetNormalType(ParamType.NegativeType);
		const TQueryHandle<FType> PositiveNormalType = GetNormalType(ParamType.PositiveType);
		const FTypeType TypeVariableNegativeType = *NegativeNormalType.Get()->As<FTypeType>();
		const FTypeType TypeVariablePositiveType = *PositiveNormalType.Get()->As<FTypeType>();

		FTypeVariableType Variable;
		Variable.Name = TypeVariableName;
		Variable.NegativeType = NegativeNormalType;
		Variable.PositiveType = PositiveNormalType;
		Variable.ExplicitParamVariable = TypeVariable;
		Variable.NegativeTypeVariable = NegativeTypeVariable;
		TypeVariableOutput.Finalize(MoveTemp(Variable));

		// `u` is bounded below by the original lower bound, above by `t`
		FTypeVariableType NegativeVariable;
		NegativeVariable.Name = NegativeTypeVariableName;
		NegativeVariable.NegativeType = Context.Execute(TypeTypeQuery, TypeVariablePositiveType.NegativeType, TypeVariableType, Verse::ETypeConstraintFlags::None);
		NegativeVariable.PositiveType = Context.Execute(TypeTypeQuery, TypeVariableNegativeType.NegativeType, TypeVariableType, Verse::ETypeConstraintFlags::None);
		NegativeVariable.ExplicitParamVariable = TypeVariable;
		NegativeTypeVariableOutput.Finalize(MoveTemp(NegativeVariable));

		// The parameter gets a new name: `t` is now the type variable's (SetName, LSA:9410). The parameter's definition in the
		// function's scope is from here the type variable. It has no name of the parameter's own to be found by.
		const TQueryHandle<FDefinition> Definition = Result.Params[ParamIndex].Node.Member.Identity.IsZero() ? TQueryHandle<FDefinition>() : FindDefinition(Result.Params[ParamIndex].Node);
		State.TypeVariables.Add(FFunctionTypeVariable{Definition, TypeVariableName, TypeVariable});
		State.TypeVariables.Add(FFunctionTypeVariable{TQueryHandle<FDefinition>(), NegativeTypeVariableName, NegativeTypeVariable});
		Result.Params[ParamIndex].Name = GenerateUnnamedParamName();
		Result.Params[ParamIndex].ImplicitParam = TypeVariable;

		ParamType.NegativeType = Context.Execute(TypeTypeQuery, NegativeTypeVariableType, NegativeTypeVariableType, TypeVariablePositiveType.Constraints);
		ParamType.PositiveType = ParamType.NegativeType;
		return true;
	}

	// As AnalyzeParam of a CExprDefinition. False if not handled.
	bool AnalyzeParam(const VerseInc::CExprDefinition& ParamAst, bool bFunction, FParamType& OutType)
	{
		const int32 ParamIndex = bFunction ? ExplicitIndex++ : INDEX_NONE;

		if (!ParamAst.ValueDomain())
		{
			// TODO: ErrSemantic_MalformedParameter, "Parameter missing type.", and the unknown type
			return false;
		}
		if (!AnalyzeType(*ParamAst.ValueDomain(), OutType))
		{
			return false;
		}

		FParamElement Element;
		if (ParamAst.Element() && !AnalyzeParamElement(ParamAst, Element))
		{
			return false;
		}

		if (Element.Invocation != nullptr)
		{
			// A parameter that is a function: what it is declared to be is what the function returns
			FParamType ParamsType;
			if (!AnalyzeParamExpression(*Element.Invocation->GetArgument(), false, ParamsType))
			{
				return false;
			}
			FEffectSet ParamFunctionEffects;
			if (!GetEffectsFromAttributes(*Scope.Scope.Get(), *Element.Invocation, Table, Table.EffectSets.FunctionDefault, ParamFunctionEffects))
			{
				return false;
			}
			OutType.NegativeType = Context.Execute(FunctionTypeQuery, ParamsType.PositiveType, OutType.NegativeType, ParamFunctionEffects, FTypeVariableList(), false, false);
			OutType.PositiveType = Context.Execute(FunctionTypeQuery, ParamsType.NegativeType, OutType.PositiveType, ParamFunctionEffects, FTypeVariableList(), false, false);
		}

		if (ParamIndex != INDEX_NONE)
		{
			// As the test of AnalyzeParam (LSA:9351-9357): a parameter whose type is a type of types is an explicit type parameter.
			// Its syntax does not say so: `t:type`, `t:subtype(c)`, and `t:a` where `a` is an alias of either.
			if (AsTypeType(&State, OutType.NegativeType) != nullptr && AsTypeType(&State, OutType.PositiveType) != nullptr)
			{
				if (!CreateExplicitTypeVariables(ParamIndex, OutType))
				{
					return false;
				}
			}
			else if (!Result.Params[ParamIndex].Node.Member.Identity.IsZero())
			{
				// From here the parameter's definition has a type, and is data
				const TQueryHandle<FDefinition> Definition = FindDefinition(Result.Params[ParamIndex].Node);
				if (!Definition.Identity.IsZero())
				{
					State.DataParams.Add(Definition);
				}
			}
			// TODO: ErrSemantic_Unimplemented, "Parameters of a function without a specified return type must be of type `type`."

			Result.Params[ParamIndex].NegativeType = OutType.NegativeType;
			Result.Params[ParamIndex].PositiveType = OutType.PositiveType;
		}

		// TODO: the default value (the Deferred_NonFunctionExpressions task of AnalyzeParam)

		// A default with no `?` is taken as named by the parameter's name (CreateExplicitParamDataDefinition)
		if (ParamAst.IsNamed() || (ParamAst.Value() && Element.Identifier != nullptr))
		{
			const uLang::CUTF8String Name(ParamAst.IsNamed() ? ParamAst.GetName().GetText() : Element.Identifier->_Symbol.GetText());
			const bool bHasValue = ParamAst.Value();
			OutType.NegativeType = Context.Execute(NamedTypeQuery, Name, OutType.NegativeType, bHasValue);
			OutType.PositiveType = Context.Execute(NamedTypeQuery, Name, OutType.PositiveType, bHasValue);
		}
		return true;
	}

	// As AnalyzeParamExpression: the type of the parameters an expression is. False if not handled.
	bool AnalyzeParamExpression(const VerseInc::CExpressionBase& ParamAst, bool bFunction, FParamType& OutType)
	{
		if (ParamAst.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
		{
			TArray<const VerseInc::CExpressionBase*> SubExprs;
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(ParamAst).GetSubExprs())
			{
				SubExprs.Add(SubExpr.Get());
			}
			return AnalyzeParamTuple(SubExprs, bFunction, OutType);
		}
		if (ParamAst.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			return AnalyzeParam(static_cast<const VerseInc::CExprDefinition&>(ParamAst), bFunction, OutType);
		}
		if (ParamAst.GetNodeType() == VerseInc::EAstNodeType::Definition_Where && bFunction)
		{
			return AnalyzeParamWhere(static_cast<const VerseInc::CExprWhere&>(ParamAst), OutType);
		}

		// TODO: the unknown type for anything else
		return false;
	}

	// As TryAnalyzeDefinitionLhs and what AnalyzeFunctionDefinition does before its type task: the function, its effects and
	// the definitions of its parameters. False if not handled.
	bool AnalyzeFunctionDefinition()
	{
		// As CreateFunction (LSA:9737): the function is a scope in the one its definition is written in. Its definitions are
		// those AddParamDefinitionsFromExpression makes, which FunctionMembersQuery has.
		State.Enclosing = Scope.Function;
		State.Scope = GetFunctionScope(Context, MakeAstNodeRef(Scope.Root, DefinitionAst), Scope.Scope);
		State.Function = State.Scope.Get()->Function;
		Members = Context.Execute(FunctionMembersQuery, State.Function);

		State.bDefined = MakeFunctionDefinitions();
		return State.bDefined;
	}

	bool MakeFunctionDefinitions()
	{
		if (GetScopeLookupKind(Scope.Scope) != EIdentifierLookupKind::Scope)
		{
			// TODO: a function where no name is looked up yet (LookupName): in a compat constraint package, and in a scope that
			// a `using` that is not handled adds to
			return false;
		}

		const VerseInc::CExpressionBase* Element = DefinitionAst.Element().Get();
		if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
		{
			// TODO: ErrSemantic_Unimplemented, "Function mutable variables with `var F()` syntax are not yet implemented.", and a live function
			return false;
		}
		InvocationAst = static_cast<const VerseInc::CExprInvocation*>(Element);
		if (!InvocationAst->GetCallee() || InvocationAst->GetCallee()->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// TODO: a callee that is no identifier (TryAnalyzeDefinitionLhs)
			return false;
		}
		IdentifierAst = static_cast<const VerseInc::CExprIdentifierUnresolved*>(InvocationAst->GetCallee().Get());

		// `(Lhs).Name(Rhs)` is `operator'.Name'(Lhs, (Rhs))`
		if (IdentifierAst->Context())
		{
			const VerseInc::CExpressionBase* ContextCore = IdentifierAst->Context().Get();
			while (ContextCore->GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
			{
				ContextCore = static_cast<const VerseInc::CExprWhere*>(ContextCore)->Lhs().Get();
			}
			if (ContextCore->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				// TODO: ErrSyntax_Unimplemented for a context that is a tuple, and a context that is no definition
				return false;
			}
			ExtensionParams.Add(IdentifierAst->Context().Get());
			ExtensionParams.Add(InvocationAst->GetArgument().Get());
			Result.ExtensionFieldAccessorKind = EExtensionFieldAccessorKind::ExtensionMethod;
		}
		if (InvocationAst->_CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets)
		{
			// TODO: ErrSemantic_SquareBracketFuncDefsDisallowed
			return false;
		}

		// TODO: the checks of a qualifier of the function's name, which is kept on the definition and which no lookup reads: in
		// a module it is to be the module (AnalyzeDefinitionQualifier, LSA:20839-20849; VerifyQualificationIsOk, LSA:20924-20994)

		// TODO: RequireNonReservedSymbol

		if (HasAttributeClassHack(*IdentifierAst, Words.ConstructorClass))
		{
			// TODO: a constructor's return types are flow types (CreateNegativeFlowType, CreatePositiveFlowType) that its body's class
			// flows into (ValidateConstructorFunctionBody); with a return type it is ErrSemantic_InvalidReturnType
			return false;
		}
		bParametricType = !DefinitionAst.ValueDomain();
		if (bParametricType && Scope.Scope.Get()->Kind == EScopeKind::Class)
		{
			// TODO: a method with no return type: the return types are flow types that the type of the body flows into
			// (ValidateFunctionBody), and a class in a class is an error (AnalyzeMacroCall_Class, LSA:5441)
			return false;
		}

		// TODO: ErrSemantic_Unimplemented, "Functions representing parametric types may not have any effect other than `converges`."
		if (!GetEffectsFromAttributes(*Scope.Scope.Get(), *InvocationAst, Table, bParametricType ? Table.EffectSets.ParametricTypeDefault : Table.EffectSets.FunctionDefault, Effects))
		{
			return false;
		}

		// TODO: what any other attribute on the parameters reports (DeferredValidateAndPropagateAttributes)
		bClosed = HasAttributeClassHack(*InvocationAst, Words.ClosedClass);

		// TODO: the checks of the effects that are tasks of AnalyzeFunctionDefinition: `converges` on a function that is not native,
		// `suspends` with `decides`, and the task class a `suspends` needs

		for (const VerseInc::CExpressionBase* ExtensionParam : ExtensionParams)
		{
			if (!AddParamDefinitionsFromExpression(*ExtensionParam, true))
			{
				return false;
			}
		}
		if (ExtensionParams.Num() == 0 && !AddParamDefinitionsFromExpression(*InvocationAst->GetArgument(), true))
		{
			return false;
		}

		// The names the function and its scope define
		TArray<uLang::CUTF8String> DefinedNames;
		for (const FFunctionMember& Member : Members.Get()->Members)
		{
			DefinedNames.AddUnique(Member.Name);
		}
		DefinedNames.Add(uLang::CUTF8String(IdentifierAst->_Symbol.GetText()));
		if (DefinesInInnerType(*InvocationAst->GetArgument(), Words.TypeMacro, DefinedNames) || (DefinitionAst.ValueDomain() && DefinesInInnerType(*DefinitionAst.ValueDomain(), Words.TypeMacro, DefinedNames))
			|| (IdentifierAst->Context() && DefinesInInnerType(*IdentifierAst->Context(), Words.TypeMacro, DefinedNames)))
		{
			// TODO: a `type{..}` in the function's scope that defines one of these names: the `_` of `type{_():type{_():int}}` is
			// ErrSemantic_AmbiguousDefinition if the two can take the same arguments (RequireUnambiguousDefinition)
			return false;
		}
		return true;
	}

	// Whether a use of the function may be analyzed while its body is. The function is then not Generalized, so the use is of the
	// function itself and flows into its return types (Instantiate, StrongConnectFunctionVertex).
	// What the body's analysis runs is the body and, through RunDefinitionTask, the definitions that an identifier in what is run
	// means. So this follows every name of the body to every definition of a module of the project that has it: no fewer than are run.
	// TODO: the functions the legacy compiler calls through CSemanticProgram, not by a name (_MapRemoveKey, _ComparableEqualOp)
	bool MayBeUsedInBody()
	{
		const uLang::CUTF8String FunctionName(IdentifierAst->_Symbol.GetText());
		if (CountIdentifiers(DefinitionAst, FunctionName) != 1)
		{
			return true;
		}

		// The definitions run: declarations of the modules of the project, which have the members of `module{..}` bodies too
		const TArray<TQueryHandle<FModuleMembers>> Modules = GetProjectModuleMembers(Context, Project);
		TArray<TQueryHandle<FDefinition>> Definitions;
		Definitions.Add(Declaration);

		const auto AddDefinitions = [&Modules, &Definitions](const uLang::CUTF8String& Name)
		{
			for (const TQueryHandle<FModuleMembers>& Module : Modules)
			{
				if (const FModuleMember* ModuleMember = FindMember(*Module.Get(), Name))
				{
					for (const TQueryHandle<FDefinition>& Definition : ModuleMember->Declarations)
					{
						Definitions.AddUnique(Definition);
					}
				}
			}
		};
		for (const uLang::CUTF8String& Operator : Words.ImplicitOperators)
		{
			AddDefinitions(Operator);
		}

		for (int32 DefinitionIndex = 0; DefinitionIndex < Definitions.Num(); ++DefinitionIndex)
		{
			const TQueryHandle<FDefinition> Definition = Definitions[DefinitionIndex];

			// A top-level member has the list of its names. A member of a `module{..}` body has the identifiers under it:
			// its top-level member's list has those of every other member of the body.
			const SAstNodeRef& Node = Definition.Get()->Node;
			TArray<uLang::CUTF8String> Names;
			if (Node.Get() == Node.Member.Get()->Ast.Root.Get())
			{
				for (const uLang::CUTF8String& Name : Node.Member.Get()->Names.Get()->Texts)
				{
					Names.Add(Name);
				}
			}
			else
			{
				AddIdentifierNames(*Node.Get(), Names);
			}
			for (const uLang::CUTF8String& Name : Names)
			{
				if (Name == FunctionName)
				{
					// In the function's own definition it is the one identifier counted above
					if (Definition != Declaration)
					{
						return true;
					}
					continue;
				}

				// As ResolveDefinition of the name, and of the names AnalyzeIdentifier makes of a field's
				AddDefinitions(Name);
				for (const uLang::CUTF8String& Prefix : Words.FieldOperatorPrefixes)
				{
					AddDefinitions(uLang::CUTF8String("%s%s%s", Prefix.AsCString(), Name.AsCString(), Words.FieldOperatorSuffix.AsCString()));
				}
			}
		}
		return false;
	}

	// As AnalyzeClass for the class that is the body of a function with no return type, and the function's return types.
	// False if not handled.
	bool AnalyzeParametricClass(FParamType& OutReturnType)
	{
		// The class is named by the parameters as they are written, which the name of a type variable is unless it is generated
		TArray<uLang::CUTF8String> ParamNames;
		AddParamNames(*InvocationAst->GetArgument(), ParamNames);
		const bool bHasOtherParam = Result.Params.ContainsByPredicate([](const FFunctionParam& Param) { return Param.ImplicitParam.IsNullOrEmpty(); });
		if (bHasOtherParam || ParamNames.Num() != Result.Params.Num() || ImplicitParamOutputs.Num() > 0 || State.TypeVariables.Num() == 0)
		{
			// TODO: ErrSemantic_Unimplemented, "Parameters of a function without a specified return type must be of type `type`.";
			// a type parameter with no name; a `where`; and a class of a function with no type variable, which is not parametric
			return false;
		}
		if (MayBeUsedInBody())
		{
			// TODO: the return types of a function that is used in its own strongly connected component (Generalized)
			return false;
		}

		// The class of a function is of its type variables, each of which is itself
		FTypeVariableSubstitutionList Substitutions;
		for (const FFunctionTypeVariable& TypeVariable : State.TypeVariables)
		{
			Substitutions.Substitutions.Add(FTypeVariableSubstitution{TypeVariable.Variable, TypeVariable.Variable, TypeVariable.Variable});
		}
		FTypeDefinition ClassDefinition;
		ClassDefinition.Declaration = Declaration;
		ClassDefinition.ClassName = GetFunctionBodyMacroName(Declaration.Get()->Name, Result.Params);
		const TQueryHandle<FType> NegativeClass = Context.Execute(ClassTypeQuery, ClassDefinition, true, Substitutions);
		const TQueryHandle<FType> PositiveClass = Context.Execute(ClassTypeQuery, ClassDefinition, false, Substitutions);

		// The return types are flow types (ValidateFunctionBody): the body's type flows into the positive one, and into the negative
		// one what a use in the body would. The body's type is CExprClassDefinition::GetResultType: never concrete
		// (CClass::GetTypeType with no scope), and a parametric class is not castable (CClass::IsCastable).
		OutReturnType.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
		OutReturnType.PositiveType = Context.Execute(TypeTypeQuery, NegativeClass, PositiveClass, Verse::ETypeConstraintFlags::None);
		Result.bParametricTypeScope = true;
		return true;
	}

	// The types of the parameters, in the legacy compiler's order. False if not handled.
	bool AnalyzeParams(FParamType& OutParamType)
	{
		return ExtensionParams.Num() > 0 ? AnalyzeParamTuple(ExtensionParams, true, OutParamType) : AnalyzeParamExpression(*InvocationAst->GetArgument(), true, OutParamType);
	}

	// As the type task of AnalyzeFunctionDefinition: the types of the parameters, then the return type. False if not handled.
	bool AnalyzeTypes(FParamType& OutParamType, FParamType& OutReturnType)
	{
		if (!AnalyzeParams(OutParamType))
		{
			return false;
		}

		// TODO: ErrSemantic_MultipleReturnValuesUnsupported for a return type that is a code block; an attribute class is no return type (ValidateNonAttributeType)
		if (!bParametricType)
		{
			return AnalyzeType(*DefinitionAst.ValueDomain(), OutReturnType);
		}

		// A function with no return type returns what its body is, which is known of a class alone: a parametric type
		bool bClass = false;
		const VerseInc::CExprMacroCall* MacroCall = nullptr;
		if (!Declaration.IsNullOrEmpty() && DefinitionAst.Value() && DefinitionAst.Value()->GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			MacroCall = static_cast<const VerseInc::CExprMacroCall*>(DefinitionAst.Value().Get());
			for (const uLang::CUTF8String& ClassMacro : Words.ClassMacros)
			{
				bClass |= VerseInc::IsPlainIdentifier(*MacroCall->Name(), ClassMacro);
			}
		}
		if (!bClass)
		{
			// TODO: every other body: the return types are flow types that the type of the body flows into (ValidateFunctionBody),
			// and ErrSemantic_InvalidReturnType, "Missing return type for function.", for a body that is no type
			return false;
		}
		if (!VerseInc::ValidateMacroForm(*MacroCall, VerseInc::ESimpleMacroForm::m1m2))
		{
			// AnalyzeMacroCall_Class makes no class
			return false;
		}
		return AnalyzeParametricClass(OutReturnType);
	}

	void Analyze()
	{
		FParamType ParamType;
		FParamType ReturnType;
		const bool bHandled = AnalyzeFunctionDefinition() && AnalyzeTypes(ParamType, ReturnType);
		FinalizeImplicitParams();
		if (!bHandled)
		{
			return;
		}

		// TODO: RequireUnambiguousDefinition of the function; ValidateFunctionTypeVariablePolarityUse and ValidateFunctionTypeVariableVarUse
		FTypeVariableList TypeVariables;
		for (const FFunctionTypeVariable& TypeVariable : State.TypeVariables)
		{
			TypeVariables.Variables.Add(TypeVariable.Variable);
		}
		Result.NegativeType = Context.Execute(FunctionTypeQuery, ParamType.PositiveType, ReturnType.NegativeType, Effects, TypeVariables, false, bClosed);
		Result.PositiveType = Context.Execute(FunctionTypeQuery, ParamType.NegativeType, ReturnType.PositiveType, Effects, TypeVariables, false, bClosed);
		Result.Kind = EFunctionSignatureKind::HasSignature;
	}
};

// The kind of the normal type of Type. Variable of a type variable of Function whose bounds are not known, which is not read.
ETypeKind GetNormalKind(FFunctionState* Function, const TQueryHandle<FType>& Type)
{
	return FindUnknownBound(Function, Type) != nullptr ? ETypeKind::Variable : GetNormalType(Type).Get()->Kind;
}

// Whether the two are one normal type
bool IsSameNormalType(FFunctionState* Function, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	if (FindUnknownBound(Function, Type1) != nullptr || FindUnknownBound(Function, Type2) != nullptr)
	{
		return Type1 == Type2;
	}
	return GetNormalType(Type1) == GetNormalType(Type2);
}
} // namespace

TQueryHandle<FType> JoinImpl(FFunctionState* Function, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	if (IsSameNormalType(Function, Type1, Type2))
	{
		return Type1;
	}

	const ETypeKind Kind1 = GetNormalKind(Function, Type1);
	const ETypeKind Kind2 = GetNormalKind(Function, Type2);
	if (Kind1 == ETypeKind::Unknown)
	{
		return Type2;
	}
	if (Kind2 == ETypeKind::Unknown)
	{
		return Type1;
	}
	if (Kind1 == ETypeKind::False)
	{
		return Type2;
	}
	if (Kind2 == ETypeKind::False)
	{
		return Type1;
	}

	// TODO: every case after these
	return TQueryHandle<FType>();
}

TQueryHandle<FType> MeetImpl(IQueryContext& Context, FFunctionState* Function, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	if (IsSameNormalType(Function, Type1, Type2))
	{
		return Type1;
	}

	const ETypeKind Kind1 = GetNormalKind(Function, Type1);
	const ETypeKind Kind2 = GetNormalKind(Function, Type2);
	if (Kind1 == ETypeKind::Void)
	{
		return Type2;
	}
	if (Kind2 == ETypeKind::Void)
	{
		return Type1;
	}
	if (Kind1 == ETypeKind::Any)
	{
		return Type2;
	}
	if (Kind2 == ETypeKind::Any)
	{
		return Type1;
	}

	// TODO: every case between these and that of two type types, none of which is of two type types
	if (Kind1 == ETypeKind::TypeType && Kind2 == ETypeKind::TypeType)
	{
		const FTypeType TypeType1 = *GetNormalType(Type1).Get()->As<FTypeType>();
		const FTypeType TypeType2 = *GetNormalType(Type2).Get()->As<FTypeType>();
		const TQueryHandle<FType> NegativeType = JoinImpl(Function, TypeType1.NegativeType, TypeType2.NegativeType);
		const TQueryHandle<FType> PositiveType = MeetImpl(Context, Function, TypeType1.PositiveType, TypeType2.PositiveType);
		if (NegativeType.Identity.IsZero() || PositiveType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}
		return Context.Execute(TypeTypeQuery, NegativeType, PositiveType, TypeType1.Constraints | TypeType2.Constraints);
	}

	// TODO: every other case
	return TQueryHandle<FType>();
}

bool MakeFunctionState(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition, FFunctionState& OutState)
{
	const FFunctionSignatureWords& Words = *Context.GetQueryData<FFunctionSignatureWords>();
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();

	// What AnalyzeFunctionSignature does up to the return type, which does not read the declaration
	const TQueryHandle<FDefinition> NoDeclaration;
	FFunctionSignature Signature;
	FSignatureAnalysis Analysis{Context, Project, Scope, Definition, NoDeclaration, Words, Table, Signature, OutState};
	const bool bDefined = Analysis.AnalyzeFunctionDefinition();
	if (bDefined)
	{
		FParamType ParamType;
		Analysis.AnalyzeParams(ParamType);
	}
	Analysis.FinalizeImplicitParams();
	return bDefined;
}

void AnalyzeFunctionSignature(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition, const TQueryHandle<FDefinition>& Declaration, FFunctionSignature& Result)
{
	const FFunctionSignatureWords& Words = *Context.GetQueryData<FFunctionSignatureWords>();
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();

	// What is known of a function of a `type{..}` is kept with the function whose signature it is in, for the identifier dump
	FFunctionState OwnState;
	FFunctionState& State = Scope.Function != nullptr ? *Scope.Function->Inner.Add_GetRef(MakeUnique<FFunctionState>()) : OwnState;

	FSignatureAnalysis Analysis{Context, Project, Scope, Definition, Declaration, Words, Table, Result, State};
	Analysis.Analyze();
	if (Result.Kind != EFunctionSignatureKind::HasSignature)
	{
		Result = FFunctionSignature();
	}
}

void FunctionSignatureQuery(IQueryContext& Context, TOutputHandle<FFunctionSignature> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(Declaration.Kind == EDeclarationKind::Function);

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);

	FFunctionSignature Result;
	if (Declaration.Scope.Get()->Kind == EScopeKind::Class)
	{
		// TODO: a method of a class, struct or interface, analyzed from the function's scope in the class's,
		// with what it reads of the one it overrides and `Self`: the signature of a member of a class, with its `semacompare`
		// facts
	}
	else
	{
		AnalyzeFunctionSignature(Context, Project, FTypeExpressionScope{Declaration.Scope, Declaration.Node, nullptr}, static_cast<const VerseInc::CExprDefinition&>(*Node), Definition, Result);
	}
	OutHandle.Finalize(MoveTemp(Result));
}
