// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/FunctionSignatureQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeRelations.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8StringBuilder.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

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
// 20 - a method of the class of a parametric type sees the generated names of the function's parameters
// 21 - what the analysis reports is added to the glitch list of the scope it runs in
// 22 - a parameter with attributes is made all the same; a parameter's type that is no type is the unknown type
// 23 - each parameter that is malformed is reported, and what is on the left of a `where` in a parameter that is a function
// 24 - a parametric type that may be used in its own body says that it is not handled for that
// 25 - a parameter is used before its type only while the parameters of its own signature are analyzed
// 26 - reports a second `constructor` on the function's name, and `suspends` with `decides`
static constexpr uint32 GFunctionSignatureAnalysisVersion = 26;

// 1 - initial version. What the query outputs is AnalyzeFunctionSignature's, whose changes are those of the version above.
// 2 - a method of a class, struct or interface is not handled
// 3 - a method of a class, struct or interface that is not the class of a parametric type has its signature
// 4 - a method of the class of a parametric type has its signature, with the type variables of the function's signature
// 5 - the glitches of the signature are the metadata of the output
static constexpr uint32 GFunctionSignatureQueryVersion = 5;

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

bool GetClassName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, uLang::CUTF8String& OutName)
{
	const FDefinition& Declaration = *Class.Get();
	if (Declaration.Kind != EDeclarationKind::Function)
	{
		OutName = Declaration.Name;
		return true;
	}

	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Class).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || !Signature.bParametricTypeScope)
	{
		// TODO: a parametric type whose signature is not handled (FunctionSignatureQuery)
		return false;
	}
	OutName = GetFunctionBodyMacroName(Declaration.Name, Signature.Params);
	return true;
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

// As SParamsInfo::_ExplicitIndex and _FirstNamedIndex of the legacy compiler while the definitions of the parameters are made
struct FParamDefinitions
{
	int32 ExplicitIndex = 0;
	int32 FirstNamedIndex = INDEX_NONE;

	// A parameter that is an error was reported, after which the legacy compiler goes on: the signature is not handled
	bool bError = false;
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
	// bReportAttributes: the parameter's definition is being made, of the function itself (CreateExplicitParamDataDefinition).
	bool AnalyzeParamElement(const VerseInc::CExprDefinition& ParamAst, FParamElement& OutElement, bool bReportAttributes = false)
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
		// (AnalyzeDefinitionQualifier, LSA:21031-21041; VerifyQualificationIsOk, LSA:21135-21205)
		if (bReportAttributes && (OutElement.Identifier->HasAttributes() || ParamAst.HasAttributes()))
		{
			// The first attribute of the definition, else of the name. The parameter is made all the same, and nothing reads
			// its attributes. Of a parameter of a parameter that is a function nothing is reported.
			const VerseInc::CExpressionBase& AttributeExpr = ParamAst.HasAttributes() ? *ParamAst._Attributes[0]._Expression : *OutElement.Identifier->_Attributes[0]._Expression;
			ReportGlitch(Scope, AttributeExpr, VerseLegacy::EDiagnostic::ErrSemantic_InvalidAttributeScope, "Attributes are not allowed on parameters.");
		}
		return true;
	}

	// As CreateExplicitParamDataDefinition. bFunction: the parameter is the function's, not one of a parameter that is a function.
	// False if not handled.
	bool CreateExplicitParamDataDefinition(const VerseInc::CExprDefinition& ParamAst, bool bFunction, FParamDefinitions& Params)
	{
		++Params.ExplicitIndex;

		FFunctionParam Param;
		if (!ParamAst.Element())
		{
			if (Params.FirstNamedIndex != INDEX_NONE)
			{
				ReportGlitch(Scope, ParamAst, VerseLegacy::EDiagnostic::ErrSemantic_NamedMustFollowNamed,
					uLang::CUTF8String("Parameter #%d must be named. Once an earlier parameter is named (prefixed with `?`) any parameters that follow must also be named.", Params.ExplicitIndex));
				Params.FirstNamedIndex = INDEX_NONE;
			}
			if (bFunction)
			{
				Param.Name = GenerateUnnamedParamName();
			}
		}
		else
		{
			// TODO: what a parameter that is not handled here reports of what follows
			FParamElement Element;
			if (!AnalyzeParamElement(ParamAst, Element, bFunction))
			{
				return false;
			}

			const uLang::CUTF8String ErrorDesc(Element.Identifier->_Symbol.GetText());
			if (ParamAst.IsNamed())
			{
				if (Params.FirstNamedIndex == INDEX_NONE)
				{
					Params.FirstNamedIndex = Params.ExplicitIndex - 1;
				}
			}
			else if (Params.FirstNamedIndex != INDEX_NONE)
			{
				ReportGlitch(Scope, ParamAst, VerseLegacy::EDiagnostic::ErrSemantic_NamedMustFollowNamed,
					uLang::CUTF8String("Parameter #%d must be named `?%s`. Once an earlier parameter is named (prefixed with `?`) any parameters that follow must also be named.", Params.ExplicitIndex,
						ErrorDesc.AsCString()));
				Params.FirstNamedIndex = INDEX_NONE;
			}

			if (ParamAst.Value() && !ParamAst.IsNamed())
			{
				// It is then taken as named
				ReportGlitch(Scope, ParamAst, VerseLegacy::EDiagnostic::ErrSemantic_DefaultMustBeNamed,
					uLang::CUTF8String("Parameter #%d should be `?%s` with a prefixed question mark indicating it matches with a named argument when specifying a value other than the default.",
						Params.ExplicitIndex, ErrorDesc.AsCString()));
			}

			FParamDefinitions InvocationParams;
			if (Element.Invocation != nullptr && !AddParamDefinitionsFromExpression(*Element.Invocation->GetArgument(), false, InvocationParams))
			{
				return false;
			}
			Params.bError |= InvocationParams.bError;

			// The name's glitches are those of DefinitionNameQuery and DefinitionConflictsQuery. A second definition of the name
			// changes no type here: a use of the name is what is not handled (AnalyzeTypeIdentifier).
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

	// As AddImplicitParamTypeVariableFromExpression and CreateImplicitParamTypeVariable. False if not handled.
	bool CreateImplicitParamTypeVariable(const VerseInc::CExpressionBase& ParamAst, FParamDefinitions& Params)
	{
		if (ParamAst.GetNodeType() != VerseInc::EAstNodeType::Definition)
		{
			// The function has no type variable of it
			ReportGlitch(Scope, ParamAst, VerseLegacy::EDiagnostic::ErrSemantic_MalformedImplicitParameter, "Implicit parameter is malformed.");
			Params.bError = true;
			return true;
		}

		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(ParamAst);
		FParamElement Element;
		if (!Definition.Element() || !AnalyzeParamElement(Definition, Element, true) || Element.Invocation != nullptr || Definition.Value() || !Definition.ValueDomain())
		{
			// TODO: one with no name, which gets a generated one; ErrSemantic_MalformedParameter; ErrSemantic_DefaultMustBeNamed for a default;
			// ErrSemantic_Unsupported for a mutable or live one and for one that is a function; ErrSemantic_MalformedImplicitParameter for no type
			return false;
		}

		const uLang::CUTF8String Name(Element.Identifier->_Symbol.GetText());
		if (CountFunctionDefinitions(Name) > 1)
		{
			// TODO: two variables of one function with one name would be two handles with one key. The glitch of the two is
			// DefinitionConflictsQuery's.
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
	bool AddParamDefinitionsFromExpression(const VerseInc::CExpressionBase& ParamAst, bool bFunction, FParamDefinitions& Params)
	{
		if (ParamAst.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
		{
			if (Params.FirstNamedIndex != INDEX_NONE)
			{
				// A tuple parameter is positional, and its elements are parameters of this list
				ReportGlitch(Scope, ParamAst, VerseLegacy::EDiagnostic::ErrSemantic_NamedMustFollowNamed,
					"A tuple parameter can't follow a named parameter. Once an earlier parameter is named (prefixed with `?`) any parameters that follow must also be named.");
				Params.FirstNamedIndex = INDEX_NONE;
			}
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(ParamAst).GetSubExprs())
			{
				if (!AddParamDefinitionsFromExpression(*SubExpr, bFunction, Params))
				{
					return false;
				}
			}
			return true;
		}
		if (ParamAst.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			return CreateExplicitParamDataDefinition(static_cast<const VerseInc::CExprDefinition&>(ParamAst), bFunction, Params);
		}
		if (ParamAst.GetNodeType() == VerseInc::EAstNodeType::Definition_Where && bFunction)
		{
			const VerseInc::CExprWhere& Where = static_cast<const VerseInc::CExprWhere&>(ParamAst);
			if (!AddParamDefinitionsFromExpression(*Where.Lhs(), bFunction, Params))
			{
				return false;
			}
			for (const uLang::TSPtr<VerseInc::CExpressionBase>& Rhs : Where.Rhs())
			{
				if (!CreateImplicitParamTypeVariable(*Rhs, Params))
				{
					return false;
				}
			}
			return true;
		}

		// TODO: the parameters the function has all the same
		if (ParamAst.GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
		{
			// A `where` in a parameter that is a function: what is on its left, and no type variable
			if (!AddParamDefinitionsFromExpression(*static_cast<const VerseInc::CExprWhere&>(ParamAst).Lhs(), bFunction, Params))
			{
				return false;
			}
			ReportGlitch(Scope, ParamAst, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Higher-rank types aren't yet implemented");
		}
		else
		{
			ReportGlitch(Scope, ParamAst, VerseLegacy::EDiagnostic::ErrSemantic_MalformedParameter, "Parameter is malformed.");
		}
		Params.bError = true;
		return true;
	}

	// The types an expression in type position in the function's scope denotes. False if not handled.
	bool AnalyzeType(const VerseInc::CExpressionBase& TypeAst, FParamType& OutType)
	{
		FTypeExpression TypeExpression;
		AnalyzeTypeTypes(Context, Project, GetTypeScope(), TypeAst, TypeExpression);
		if (TypeExpression.Kind != ETypeExpressionKind::IsType)
		{
			// Not handled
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
		const auto IsTypeOrUnknown = [this](const TQueryHandle<FType>& Type)
		{
			return AsTypeType(&State, Type) != nullptr || (FindUnknownBound(&State, Type) == nullptr && GetNormalType(Type).Get()->Kind == ETypeKind::Unknown);
		};
		if (!IsTypeOrUnknown(ParamType.NegativeType) || !IsTypeOrUnknown(ParamType.PositiveType))
		{
			// TODO: the variable is then of the unknown type
			ReportGlitch(Scope, ParamAst, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Implicit parameters of non-`type` and non-`subtype` type aren't yet implemented.");
			return false;
		}
		if (AsTypeType(&State, ParamType.NegativeType) == nullptr || AsTypeType(&State, ParamType.PositiveType) == nullptr)
		{
			// TODO: a variable of the unknown type, which an error in its type makes it
			return false;
		}

		// As Constrain of the positive bound to the negative type, and of the positive type to the negative bound: each flows over
		// the flow edge into the other bound (MergeNegativeChild and MergePositiveChild in ConstrainImpl, which meet and join).
		// TODO: ErrSemantic_IncompatibleArgument if either cannot be constrained
		FFunctionTypeVariable& TypeVariable = State.TypeVariables[ParamOffset];
		FTypeVariableType Variable;
		Variable.Name = TypeVariable.Name;
		const uint32 UploadedAtFNVersion = GetUploadedAtFNVersion(*State.Scope.Get());
		FTypeRelationContext MeetRelation{Context, Project, UploadedAtFNVersion, &State};
		FTypeRelationContext JoinRelation{Context, Project, UploadedAtFNVersion, &State};
		Variable.NegativeType = Meet(MeetRelation, TypeVariable.NegativeType, ParamType.NegativeType);
		Variable.PositiveType = Join(JoinRelation, TypeVariable.PositiveType, ParamType.PositiveType);
		if (Variable.NegativeType.Identity.IsZero() || Variable.PositiveType.Identity.IsZero())
		{
			// TODO: what Meet and Join do not handle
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
			// TODO: the legacy compiler makes a second definition of the name. Two type variables of one name would be two
			// handles with one key here. The glitch of the two is DefinitionConflictsQuery's.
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
			// TODO: the parameter is then of the unknown type
			ReportGlitch(Scope, ParamAst, VerseLegacy::EDiagnostic::ErrSemantic_MalformedParameter, "Parameter missing type.");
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
			if (!GetEffectsFromAttributes(*Scope.Scope.Get(), *Element.Invocation, Table, Table.EffectSets.FunctionDefault, Scope.Glitches, ParamFunctionEffects))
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
					State.DataParamTypes.Add(OutType.PositiveType);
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

	// As GetBuiltInAttributeHack of `constructor` on the function's name, which reports each after the first (LSA:8449-8471)
	void ReportRedundantConstructors()
	{
		bool bFound = false;
		for (const VerseInc::SAttribute& Attribute : IdentifierAst->_Attributes)
		{
			if (!IsAttributeHack(Attribute, Words.ConstructorClass))
			{
				continue;
			}
			if (bFound)
			{
				ReportGlitch(Scope, *Attribute._Expression, VerseLegacy::EDiagnostic::ErrSemantic_InvalidEffectDeclaration,
					uLang::CUTF8String("Redundant effect attribute <%s>", Words.ConstructorClass.AsCString()));
			}
			bFound = true;
		}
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
		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var)
		{
			const VerseInc::CExpressionBase* Operand = static_cast<const VerseInc::CExprVar&>(*Element).Operand().Get();
			if (Operand->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation
				&& static_cast<const VerseInc::CExprInvocation&>(*Operand).GetCallee()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				// As AnalyzeFunctionDefinition (LSA:9794-9800)
				ReportGlitch(Scope, DefinitionAst, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Function mutable variables with `var F()` syntax are not yet implemented.");
			}
		}
		if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
		{
			// TODO: the function `var F()` defines all the same, and a live function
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
				// TODO: the function of a context that is a tuple, which is reported as the form of its left side
				// (DefinitionQuery) and has no parameter of the context, and a context that is no definition
				return false;
			}
			ExtensionParams.Add(IdentifierAst->Context().Get());
			ExtensionParams.Add(InvocationAst->GetArgument().Get());
			Result.ExtensionFieldAccessorKind = EExtensionFieldAccessorKind::ExtensionMethod;
		}
		if (InvocationAst->_CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets)
		{
			// TODO: the function of square brackets, which are reported as the form of its left side (DefinitionQuery) and
			// which the legacy compiler analyzes as any other
			return false;
		}

		// A qualifier of the function's name is kept on the definition and no lookup reads it. Its checks are
		// DefinitionQualifierQuery's (AnalyzeDefinitionQualifier, LSA:21031-21041).

		// As AnalyzeFunctionDefinition (LSA:9815-9845): the effects, before anything else of the function is analyzed
		ReportRedundantConstructors();
		FFunctionDefinitionEffects DefinitionEffects;
		const bool bHasEffects = GetFunctionDefinitionEffects(Context, *Scope.Scope.Get(), Table, DefinitionAst, *InvocationAst, Scope.Glitches, DefinitionEffects);
		const bool bMarkedAsConstructor = DefinitionEffects.bMarkedAsConstructor;
		bParametricType = DefinitionEffects.bParametricType;
		Effects = DefinitionEffects.Effects;
		if (!bHasEffects)
		{
			return false;
		}
		if (bParametricType && VerseLegacy::VerseFN::UploadedAtFNVersion::DisableParametricTypeEffectSpecifiers(GetUploadedAtFNVersion(*Scope.Scope.Get())) && Effects != DefinitionEffects.DefaultEffects)
		{
			ReportGlitch(Scope, DefinitionAst, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Functions representing parametric types may not have any effect other than `converges`.");
		}

		// As the Deferred_ValidateAttributes task of the effects (LSA:10266-10281), which reads the effects alone
		// TODO: ErrSemantic_AsyncRequiresTaskClass of a `suspends` function of a program with no `/Verse.org/Concurrency/task`
		// (GetTaskFunction)
		if (Effects[EVerseEffect::Suspends] && Effects[EVerseEffect::Decides])
		{
			// On the definee, as GetDefineeAst
			ReportGlitch(Scope, *DefinitionAst.Element(), VerseLegacy::EDiagnostic::ErrSemantic_MutuallyExclusiveEffects,
				"The suspends and decides effects are mutually exclusive and may not be used together.");
		}

		if (bMarkedAsConstructor)
		{
			// TODO: a constructor's return types are flow types (CreateNegativeFlowType, CreatePositiveFlowType) that its body's class
			// flows into (ValidateConstructorFunctionBody)
			return false;
		}
		if (bParametricType && Scope.Scope.Get()->Kind == EScopeKind::Class)
		{
			// TODO: a method with no return type: the return types are flow types that the type of the body flows into
			// (ValidateFunctionBody). A class in a class is an error, which FunctionBodyQuery reports (AnalyzeMacroCall_Class).
			return false;
		}

		// TODO: what any other attribute on the parameters reports (DeferredValidateAndPropagateAttributes)
		bClosed = HasAttributeClassHack(*InvocationAst, Words.ClosedClass);

		// One list of parameters: of an extension method the two are the elements of one tuple
		FParamDefinitions Params;
		for (const VerseInc::CExpressionBase* ExtensionParam : ExtensionParams)
		{
			if (!AddParamDefinitionsFromExpression(*ExtensionParam, true, Params))
			{
				return false;
			}
		}
		if (ExtensionParams.Num() == 0 && !AddParamDefinitionsFromExpression(*InvocationAst->GetArgument(), true, Params))
		{
			return false;
		}
		if (Params.bError)
		{
			// TODO: what the types of the other parameters and the return type report (AnalyzeParam)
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
	// TODO: one finder with the walk of the class of a parametric type in ProjectTypeDependenciesQuery (AddClassTypeNames)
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
			Result.Kind = EFunctionSignatureKind::UsedInBody;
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
		TGuardValue<bool> AnalyzingGuard(State.bAnalyzingParams, true);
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
			// ErrSemantic_InvalidReturnType, "Missing return type for function.", for a body that is no type, and
			// ErrSemantic_Unimplemented, "Recursive types are not yet implemented.", for a type that is made of itself
			// (RequireTypeIsNotRecursive, LSA:10362 and 23862)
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

		// The uses of the type variables in these types are FunctionDefinitionValidationQuery's to check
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
} // namespace

bool IsMarkedAsConstructor(IQueryContext& Context, const VerseInc::CExprIdentifierUnresolved& FunctionName)
{
	return HasAttributeClassHack(FunctionName, Context.GetQueryData<FFunctionSignatureWords>()->ConstructorClass);
}

bool IsConstructorFunctionBody(IQueryContext& Context, const FDefinition& Class)
{
	if (Class.Kind != EDeclarationKind::Function)
	{
		return false;
	}
	const VerseInc::CExprIdentifierUnresolved* FunctionName = GetDefinedName(static_cast<const VerseInc::CExprDefinition&>(*Class.Node.Get()));
	return FunctionName != nullptr && IsMarkedAsConstructor(Context, *FunctionName);
}

bool GetFunctionDefinitionEffects(IQueryContext& Context, const FScope& Scope, const FBuiltInTable& Table, const VerseInc::CExprDefinition& Definition,
	const VerseInc::CExprInvocation& Invocation, FGlitchList* Glitches, FFunctionDefinitionEffects& OutEffects)
{
	check(Invocation.GetCallee() && Invocation.GetCallee()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved);
	OutEffects.bMarkedAsConstructor = IsMarkedAsConstructor(Context, static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Invocation.GetCallee()));
	OutEffects.bParametricType = !OutEffects.bMarkedAsConstructor && !Definition.ValueDomain();
	OutEffects.DefaultEffects = OutEffects.bParametricType ? Table.EffectSets.ParametricTypeDefault : Table.EffectSets.FunctionDefault;
	return GetEffectsFromAttributes(Scope, Invocation, Table, OutEffects.DefaultEffects, Glitches, OutEffects.Effects);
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

bool MakeParametricTypeState(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function, FFunctionState& OutState)
{
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Function).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || !Signature.bParametricTypeScope)
	{
		return false;
	}

	OutState.Function = Function;
	OutState.Scope = Context.Execute(ScopeQuery, MakeFunctionScopeKey(Function));
	OutState.bDefined = true;

	const FFunctionMembers& Members = *Context.Execute(FunctionMembersQuery, Function).Get();
	for (const FFunctionParam& Param : Signature.Params)
	{
		// Every parameter of a parametric type is an explicit type parameter with a name (AnalyzeParametricClass)
		check(!Param.ImplicitParam.IsNullOrEmpty());
		const FFunctionMember* Member = Members.Members.FindByPredicate([&Param](const FFunctionMember& Candidate) { return Candidate.Node.Hash == Param.Node.Id.Hash; });
		check(Member != nullptr);

		const FTypeVariableType& Variable = *Param.ImplicitParam.Get();
		OutState.TypeVariables.Add(FFunctionTypeVariable{Member->Definition, Variable.Name, Param.ImplicitParam});
		OutState.TypeVariables.Add(FFunctionTypeVariable{TQueryHandle<FDefinition>(), Variable.NegativeTypeVariable.Get()->Name, Variable.NegativeTypeVariable});

		// The names CreateExplicitTypeVariables generated, in its order: a method of the class sees them (GenerateUniqueName)
		OutState.GeneratedNames.Add(Variable.NegativeTypeVariable.Get()->Name);
		OutState.GeneratedNames.Add(Param.Name);
	}
	return true;
}

bool MakeBodyFunctionState(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function, FFunctionState& OutState)
{
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Function).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || Signature.bParametricTypeScope)
	{
		// TODO: a signature that is not handled, and the function of a parametric type (_bIsParametricTypeScope, LSA:6225, 7118), whose value is its class
		return false;
	}

	OutState.Function = Function;
	OutState.Scope = Context.Execute(ScopeQuery, MakeFunctionScopeKey(Function));
	OutState.bDefined = true;

	const FFunctionMembers& Members = *Context.Execute(FunctionMembersQuery, Function).Get();
	const auto FindParamDefinition = [&Members](const FFunctionParam& Param)
	{
		const FFunctionMember* Member = Members.Members.FindByPredicate([&Param](const FFunctionMember& Candidate) { return Candidate.Node.Hash == Param.Node.Id.Hash; });
		return Member != nullptr ? Member->Definition : TQueryHandle<FDefinition>();
	};

	// The type variables in the order the signature made them, which the function's type keeps
	for (const TQueryHandle<FTypeVariableType>& TypeVariable : Signature.PositiveType.Get()->TypeVariables)
	{
		const FTypeVariableType& Variable = *TypeVariable.Get();
		FFunctionTypeVariable& StateVariable = OutState.TypeVariables.AddDefaulted_GetRef();
		StateVariable.Name = Variable.Name;
		StateVariable.Variable = TypeVariable;
		if (const FFunctionParam* Param = Signature.Params.FindByPredicate([&TypeVariable](const FFunctionParam& Candidate) { return Candidate.ImplicitParam == TypeVariable; }))
		{
			// Of an explicit type parameter (CreateExplicitTypeVariables), whose second variable has no definition
			StateVariable.Definition = Param->Node.Member.Identity.IsZero() ? TQueryHandle<FDefinition>() : FindParamDefinition(*Param);
		}
		else if (!Signature.Params.ContainsByPredicate(
					 [&TypeVariable](const FFunctionParam& Candidate) { return !Candidate.ImplicitParam.IsNullOrEmpty() && Candidate.ImplicitParam.Get()->NegativeTypeVariable == TypeVariable; }))
		{
			// Of a `where` (CreateImplicitParamTypeVariable): one function has one definition of the name
			const FFunctionMember* Member = Members.Members.FindByPredicate(
				[&Variable](const FFunctionMember& Candidate) { return Candidate.Name == Variable.Name && Candidate.Definition.Get()->Kind == EDeclarationKind::TypeVariable; });
			if (Member == nullptr)
			{
				// TODO: a `where` in the type of a parameter that is a function, whose variable is no member of this function (CreateImplicitParamTypeVariable, LSA:8903)
				return false;
			}
			StateVariable.Definition = Member->Definition;
		}
	}

	for (const FFunctionParam& Param : Signature.Params)
	{
		if (!Param.ImplicitParam.IsNullOrEmpty())
		{
			// The names CreateExplicitTypeVariables generated
			OutState.GeneratedNames.Add(Param.ImplicitParam.Get()->NegativeTypeVariable.Get()->Name);
			OutState.GeneratedNames.Add(Param.Name);
		}
		else if (Param.Node.Member.Identity.IsZero())
		{
			// As GenerateUnnamedParamName
			OutState.GeneratedNames.Add(Param.Name);
		}
		else if (const TQueryHandle<FDefinition> Definition = FindParamDefinition(Param); !Definition.Identity.IsZero())
		{
			OutState.DataParams.Add(Definition);
			OutState.DataParamTypes.Add(Param.PositiveType);
		}
	}
	return true;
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
		// Why it is not handled is kept
		const EFunctionSignatureKind Kind = Result.Kind;
		Result = FFunctionSignature();
		Result.Kind = Kind;
	}
}

void FunctionSignatureQuery(IQueryContext& Context, TOutputHandle<FFunctionSignature> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(Declaration.Kind == EDeclarationKind::Function);

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);

	// A method is analyzed as a function of a module, from the function's scope in the class's (AnalyzeMemberDefinitions,
	// LSA:4778-4789). Its type task reads nothing of a method it overrides.
	// TODO: of a method, no ValidateNonAttributeType of the return type in an attribute class (LSA:10053-10060)
	FFunctionSignature Result;
	FFunctionState ClassFunction;
	FTypeExpressionScope Scope;
	FGlitchList Glitches;
	if (GetMemberScope(Context, Project, Declaration.Scope, Declaration.Node, ClassFunction, Scope))
	{
		Scope.Glitches = &Glitches;
		AnalyzeFunctionSignature(Context, Project, Scope, static_cast<const VerseInc::CExprDefinition&>(*Node), Definition, Result);
	}
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
