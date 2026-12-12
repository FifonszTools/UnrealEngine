// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypeDeclarationQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Algo/BinarySearch.h"
#include "Algo/Sort.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

// 1 - initial version
// 2 - a definition whose name has a context, as `X.c := class{}`, is not handled
// 3 - a type alias asks for what it names with no walk of the source first: a ring is cut where a name is used (TypeDependenciesQuery)
// 4 - a class or enum macro whose clauses ValidateMacroForm rejects is not handled
// 5 - what a type alias names is analyzed in the scope the alias is written in
// 6 - which definition a member is comes from GetDefinitionKind
// 7 - a type alias whose value is a definition is not handled from the upload version that makes it an error
static constexpr uint32 GDeclaredTypeQueryVersion = 7;

// 1 - initial version
// 2 - names are looked up from the scope each definition is written in
// 3 - has the definitions of the modules `module{..}` definitions make
// 4 - takes and outputs handles of DefinitionQuery, each an FDefinition
// 5 - a name in a function's signature is looked up from the function's scope
// 6 - a name used in a scope that a `using` that is not handled adds to names no definition
// 7 - an identifier with a qualifier or a context names what LookupIdentifier says
static constexpr uint32 GTypeDependenciesQueryVersion = 7;

// What ProjectTypeDependenciesQuery makes a handle for
struct FTypeDependenciesKey
{
	TQueryHandle<FDefinition> Definition;
};
NESS_REFLECT_STRUCT(, FTypeDependenciesKey, void, Definition);

// The macros that define a type
struct FTypeDeclarationWords
{
	// `class`, `struct`, `interface`, in the order of EClassDefinitionKind
	TArray<uLang::CUTF8String> ClassMacros;

	// `enum`
	uLang::CUTF8String EnumMacro;

	// `type`
	uLang::CUTF8String TypeMacro;

	// `scoped`
	uLang::CUTF8String ScopedMacro;

	// `module`
	uLang::CUTF8String ModuleMacro;

	// The upload version from which a definition as the value of a type alias is an error
	uint32 NoDefinitionAsAliasValueVersion = 0;
};
NESS_REFLECT_STRUCT(, FTypeDeclarationWords, void, ClassMacros, EnumMacro, TypeMacro, ScopedMacro, ModuleMacro, NoDefinitionAsAliasValueVersion);

// From the reserved symbols and the upload version tests (UploadedAtFNVersion.h) of the legacy compiler
static FTypeDeclarationWords MakeTypeDeclarationWords()
{
	using namespace VerseLegacy;

	FTypeDeclarationWords Words;
	for (const EReservedSymbol Symbol : {EReservedSymbol::Class, EReservedSymbol::Struct, EReservedSymbol::Interface})
	{
		Words.ClassMacros.Add(uLang::CUTF8String(GetReservedSymbol(Symbol)));
	}
	Words.EnumMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Enum));
	Words.TypeMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Type));
	Words.ScopedMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Scoped));
	Words.ModuleMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Module));

	// DisallowDefinitionAsTypeAliasValue
	Words.NoDefinitionAsAliasValueVersion = 4500;

	return Words;
}

void AddTypeDeclarationWords(FQueryRegistration& Registration)
{
	Registration.AddData(MakeTypeDeclarationWords());
}

static void RegisterTypeDeclarationQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&DeclaredTypeQuery, "DeclaredTypeQuery")
		.AddVersion(GDeclaredTypeQueryVersion)
		.AddData(MakeTypeDeclarationWords());
	AddIdentifierLookup(Session.RegisterQuery(&ProjectTypeDependenciesQuery, "ProjectTypeDependenciesQuery")
			.AddVersion(GTypeDependenciesQueryVersion));
	Session.RegisterQuery(&TypeDependenciesQuery, "TypeDependenciesQuery")
		.AddVersion(GTypeDependenciesQueryVersion);
}
static const FQueryRegistrar GTypeDeclarationQueriesRegistrar(&RegisterTypeDeclarationQueries);

bool DefinesNoType(EDeclarationKind Kind)
{
	// TODO: a parametric type `c(t:type) := class{}` is a function (AnalyzeFunctionDefinition)
	// An enumerator is a value: ErrSemantic_ExpectedType (GetTypeTypes of a CExprEnumLiteral)
	return Kind == EDeclarationKind::Data || Kind == EDeclarationKind::Function || Kind == EDeclarationKind::Import || Kind == EDeclarationKind::Enumerator;
}

// The value of a declaration that defines a type, null if it defines none or is not handled
static const VerseInc::CExpressionBase* GetTypeDefinitionValue(const FDefinition& Declaration)
{
	if (DefinesNoType(Declaration.Kind))
	{
		return nullptr;
	}
	if (Declaration.Kind != EDeclarationKind::TypeDefinition && Declaration.Kind != EDeclarationKind::TypeAlias)
	{
		// TODO: a `castable_subtype` family or `generator` call with no value domain is a type alias too
		// (TypeUnlessDefined, TypeIfGenerators: the IsBuiltIn and EnableGenerators tests of AnalyzeDefinition).
		// A `module{..}` definition is found by a lookup as its module, and not as a declaration.
		return nullptr;
	}

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);

	// With no `var`, `live` or parameters, the element is the identifier
	const VerseInc::CExpressionBase& Element = *DefinitionNode.Element();
	const bool bHasContext = Element.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
		&& static_cast<const VerseInc::CExprIdentifierUnresolved&>(Element).Context();
	if (Declaration.bVar || Declaration.bLive || bHasContext || DefinitionNode.ValueDomain())
	{
		// TODO: ErrSemantic_LhsNotDefineable for `var`, `(Lhs).Name` and a value domain (AnalyzeTypeDefinition).
		// AnalyzeTypeAlias, which a TypeAlias declaration goes to, has no such test: what it does with these is not handled either.
		return nullptr;
	}
	return DefinitionNode.Value().Get();
}

// As the choice AnalyzeDefinition (LSA:21067-21174) and AnalyzeTypeDefinition (LSA:22382-22452) make for a definition at module
// scope, and the definition each choice creates
static bool GetDefinitionKind(const FDefinition& Declaration, const FTypeDeclarationWords& Words, EDefinitionKind& OutKind)
{
	if (IsBuiltIn(Declaration))
	{
		OutKind = Declaration.BuiltIn.Get()->Kind;
		return true;
	}
	if (IsModule(Declaration))
	{
		OutKind = EDefinitionKind::Module;
		return true;
	}

	if (Declaration.Kind == EDeclarationKind::Parameter)
	{
		// Data (CreateExplicitParamDataDefinition, LSA:9092), or the type variable of an explicit type parameter (AnalyzeParam,
		// LSA:9389): the analysis of the parameter's type says which, and GetFunctionMemberState has its answer
		return false;
	}
	if (Declaration.Kind == EDeclarationKind::TypeVariable)
	{
		// As CreateImplicitParamTypeVariable (LSA:8877)
		OutKind = EDefinitionKind::TypeVariable;
		return true;
	}
	if (Declaration.Kind == EDeclarationKind::Enumerator)
	{
		// As CreateEnumerator (LSA:6925)
		OutKind = EDefinitionKind::Enumerator;
		return true;
	}

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	if (Node == nullptr || Node->GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return false;
	}
	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Node);
	const VerseInc::CExprIdentifierUnresolved* Name = GetDefinedName(Definition);

	if (Declaration.Kind == EDeclarationKind::Function)
	{
		// TODO: `var F()` and a live function are errors (AnalyzeFunctionDefinition)
		OutKind = EDefinitionKind::Function;
		return !Declaration.bVar && !Declaration.bLive;
	}
	if (Declaration.Kind == EDeclarationKind::Data)
	{
		// An extension field is an error and no data member (AnalyzeDataDefinition)
		OutKind = EDefinitionKind::Data;
		return Name != nullptr && !Name->Context();
	}
	if (Declaration.Kind == EDeclarationKind::Import)
	{
		// TODO: an error and no module alias where `import` is called with square brackets or its argument is no path
		// (AnalyzeImport, LSA:22566-22578): a lookup finds the member, the legacy compiler nothing
		OutKind = EDefinitionKind::ModuleAlias;
		return !Declaration.bVar && !Declaration.bLive && Name != nullptr && !Name->Context() && !Definition.ValueDomain();
	}
	if (Declaration.Kind != EDeclarationKind::TypeAlias && Declaration.Kind != EDeclarationKind::TypeDefinition && Declaration.Kind != EDeclarationKind::Module
		&& Declaration.Kind != EDeclarationKind::TypeUnlessDefined && Declaration.Kind != EDeclarationKind::TypeIfGenerators)
	{
		return false;
	}

	if (Declaration.bVar || Declaration.bLive || Name == nullptr || Name->Context() || Definition.ValueDomain())
	{
		// TODO: ErrSemantic_LhsNotDefineable for `var`, `(Lhs).Name` and a value domain (AnalyzeTypeDefinition, LSA:22386-22392),
		// which makes no definition: a lookup finds the member, the legacy compiler nothing.
		// AnalyzeTypeAlias has no such test: what it does with these is not handled. A `castable_subtype` family or `generator`
		// call goes to one or the other, or with a value domain is data, by what is in scope and the package's upload version.
		return false;
	}

	// With none of those, a `castable_subtype` family or `generator` call is a type alias whichever way AnalyzeDefinition takes
	// it: AnalyzeTypeDefinition, or AnalyzeTypeAlias as a definition with no value domain at module scope
	const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration);
	if (MacroCall == nullptr || VerseInc::IsPlainIdentifier(*MacroCall->Name(), Words.TypeMacro))
	{
		if (Definition.Value() && Definition.Value()->GetNodeType() == VerseInc::EAstNodeType::Definition
			&& GetUploadedAtFNVersion(*Declaration.Scope.Get()) >= Words.NoDefinitionAsAliasValueVersion)
		{
			// TODO: ErrSemantic_Unsupported, "The value of a type alias can't be a definition.", as `s := r := struct{}`
			// (AnalyzeTypeAlias), which makes no definition: a lookup finds the member, the legacy compiler nothing
			return false;
		}

		// AnalyzeTypeAlias makes the alias before what it names is analyzed
		OutKind = EDefinitionKind::TypeAlias;
		return true;
	}
	if (VerseInc::IsPlainIdentifier(*MacroCall->Name(), Words.ScopedMacro))
	{
		// A scoped access level is a class (CScopedAccessLevelDefinition)
		// TODO: an error and no definition where the macro is not of one clause, or the clause is empty
		// (AnalyzeMacroCall_Scoped, LSA:8320-8329): a lookup finds the member, the legacy compiler nothing
		OutKind = EDefinitionKind::Class;
		return true;
	}
	for (const uLang::CUTF8String& ClassMacro : Words.ClassMacros)
	{
		if (VerseInc::IsPlainIdentifier(*MacroCall->Name(), ClassMacro))
		{
			OutKind = EDefinitionKind::Class;
			return true;
		}
	}
	if (VerseInc::IsPlainIdentifier(*MacroCall->Name(), Words.EnumMacro))
	{
		// TODO: an error and no enumeration where the macro is not of one clause (AnalyzeMacroCall_Enum, LSA:6839-6841):
		// a lookup finds the member, the legacy compiler nothing
		OutKind = EDefinitionKind::Enumeration;
		return true;
	}
	if (VerseInc::IsPlainIdentifier(*MacroCall->Name(), Words.ModuleMacro))
	{
		OutKind = EDefinitionKind::Module;
		return true;
	}

	// TODO: `union`, which is a definition only with verse.EnableUnions (AnalyzeMacroCall_Union)
	return false;
}

bool GetDefinitionKind(IQueryContext& Context, const FDefinition& Definition, EDefinitionKind& OutKind)
{
	return GetDefinitionKind(Definition, *Context.GetQueryData<FTypeDeclarationWords>(), OutKind);
}

// The `class`, `struct` or `interface` macro that is the value of Declaration, a definition of a module or snippet, or the body
// of Declaration, a function with no return type. Null if AnalyzeMacroCall_Class makes no class of it.
static const VerseInc::CExprMacroCall* GetClassMacroCall(const FDefinition& Declaration, const FTypeDeclarationWords& Words, EClassDefinitionKind& OutKind)
{
	const VerseInc::CExprMacroCall* MacroCall = nullptr;
	if (Declaration.Kind == EDeclarationKind::Function)
	{
		// The body of a function with no return type is analyzed as the value of a definition (LSA:10193-10196); with one it
		// is too late to define a type (LSA:5431-5438)
		// TODO: `var F()` and a live function are errors (AnalyzeFunctionDefinition)
		const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
		check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
		const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);
		if (Declaration.bVar || Declaration.bLive || DefinitionNode.ValueDomain() || !DefinitionNode.Value() || DefinitionNode.Value()->GetNodeType() != VerseInc::EAstNodeType::MacroCall)
		{
			return nullptr;
		}
		MacroCall = static_cast<const VerseInc::CExprMacroCall*>(DefinitionNode.Value().Get());
	}
	else
	{
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (GetTypeDefinitionValue(Declaration) == nullptr || !GetDefinitionKind(Declaration, Words, Kind) || Kind != EDefinitionKind::Class)
		{
			return nullptr;
		}
		MacroCall = GetTypeMacroCall(Declaration);
	}

	// Not `scoped`, a class of another kind (CreateNewScopedAttributeClass)
	int32 MacroIndex = INDEX_NONE;
	for (int32 Index = 0; Index < Words.ClassMacros.Num(); ++Index)
	{
		if (VerseInc::IsPlainIdentifier(*MacroCall->Name(), Words.ClassMacros[Index]))
		{
			MacroIndex = Index;
		}
	}
	if (MacroIndex == INDEX_NONE || !VerseInc::ValidateMacroForm(*MacroCall, VerseInc::ESimpleMacroForm::m1m2))
	{
		// AnalyzeMacroCall_Class makes no class
		return nullptr;
	}
	OutKind = static_cast<EClassDefinitionKind>(MacroIndex);
	return MacroCall;
}

const VerseInc::CExprMacroCall* GetClassMacroCall(IQueryContext& Context, const FDefinition& Definition, EClassDefinitionKind& OutKind)
{
	// As AnalyzeTypeDefinition, which refuses a type outside a module or snippet (LSA:22394-22400), and the test of
	// AnalyzeMacroCall_Class for the function a class is the body of (LSA:5441)
	if (!IsSourceMember(Definition) || !IsModuleOrSnippet(*Definition.Scope.Get()))
	{
		return nullptr;
	}
	return GetClassMacroCall(Definition, *Context.GetQueryData<FTypeDeclarationWords>(), OutKind);
}

// The `enum` macro that is the value of Declaration, null if AnalyzeMacroCall_Enum makes no enumeration of it
static const VerseInc::CExprMacroCall* GetEnumMacroCall(const FDefinition& Declaration, const FTypeDeclarationWords& Words)
{
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (GetTypeDefinitionValue(Declaration) == nullptr || !GetDefinitionKind(Declaration, Words, Kind) || Kind != EDefinitionKind::Enumeration)
	{
		return nullptr;
	}
	const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration);
	return VerseInc::ValidateMacroForm(*MacroCall, VerseInc::ESimpleMacroForm::m1) ? MacroCall : nullptr;
}

const VerseInc::CExprMacroCall* GetEnumMacroCall(IQueryContext& Context, const FDefinition& Definition)
{
	// As AnalyzeTypeDefinition and AnalyzeMacroCall_Enum, which refuse one outside a module or snippet (LSA:22394-22400, 6852)
	if (!IsSourceMember(Definition) || Definition.Kind != EDeclarationKind::TypeDefinition || !IsModuleOrSnippet(*Definition.Scope.Get()))
	{
		return nullptr;
	}
	return GetEnumMacroCall(Definition, *Context.GetQueryData<FTypeDeclarationWords>());
}

// The expression a type alias names, null if Declaration is not a type alias DeclaredTypeQuery handles
static const VerseInc::CExpressionBase* GetAliasedExpression(const FDefinition& Declaration, const FTypeDeclarationWords& Words)
{
	const VerseInc::CExpressionBase* Value = GetTypeDefinitionValue(Declaration);
	EDefinitionKind Kind = EDefinitionKind::Data;
	return Value != nullptr && GetDefinitionKind(Declaration, Words, Kind) && Kind == EDefinitionKind::TypeAlias ? Value : nullptr;
}

const VerseInc::CExpressionBase* GetAliasedExpression(IQueryContext& Context, const FDefinition& Declaration)
{
	return GetAliasedExpression(Declaration, *Context.GetQueryData<FTypeDeclarationWords>());
}

// The type type of the definition GetDefinitionKind says the legacy compiler makes
void DeclaredTypeQuery(IQueryContext& Context, TOutputHandle<FDeclaredType> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	const FTypeDeclarationWords& Words = *Context.GetQueryData<FTypeDeclarationWords>();

	FDeclaredType Result;
	const VerseInc::CExpressionBase* Value = GetTypeDefinitionValue(Declaration);
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (Value == nullptr || !GetDefinitionKind(Declaration, Words, Kind))
	{
		// TODO: `union`, only with verse.EnableUnions (AnalyzeMacroCall_Union)
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	FTypeDefinition TypeDefinition;
	TypeDefinition.Declaration = Definition;

	if (Kind == EDefinitionKind::Class)
	{
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Declaration, Words, ClassKind) == nullptr)
		{
			// TODO: `scoped`, a class (CreateNewScopedAttributeClass). Of a macro of the wrong form AnalyzeMacroCall_Class makes
			// no class.
			OutHandle.Finalize(MoveTemp(Result));
			return;
		}
		// As CScope::CreateClass in AnalyzeMacroCall_Class, which makes the class and its negative class, and CClass::GetTypeType
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = Context.Execute(ClassTypeQuery, TypeDefinition, true, FTypeVariableSubstitutionList());
		Result.PositiveType = Context.Execute(ClassTypeQuery, TypeDefinition, false, FTypeVariableSubstitutionList());
	}
	else if (Kind == EDefinitionKind::Enumeration)
	{
		if (GetEnumMacroCall(Declaration, Words) == nullptr)
		{
			// AnalyzeMacroCall_Enum makes no enumeration
			OutHandle.Finalize(MoveTemp(Result));
			return;
		}
		// As CScope::CreateEnumeration in AnalyzeMacroCall_Enum, and the Enumeration case of AnalyzeIdentifier
		Result.Kind = ETypeExpressionKind::IsType;
		Result.PositiveType = Context.Execute(DefinitionTypeQuery, ETypeKind::Enumeration, TypeDefinition);
		Result.NegativeType = Result.PositiveType;
	}
	else if (Kind == EDefinitionKind::TypeAlias)
	{
		// As the Deferred_Type task of AnalyzeTypeAlias
		const FTypeExpression& AliasedType = *Context.Execute(TypeExpressionQuery, Project, Declaration.Scope, MakeAstNodeRef(Declaration.Node, *Value)).Get();
		if (AliasedType.Kind == ETypeExpressionKind::IsType)
		{
			// As CTypeAlias::InitType: one alias type if the two types are one, as the same arguments give the same handle
			Result.Kind = ETypeExpressionKind::IsType;
			Result.NegativeType = Context.Execute(AliasTypeQuery, TypeDefinition, AliasedType.NegativeType);
			Result.PositiveType = Context.Execute(AliasTypeQuery, TypeDefinition, AliasedType.PositiveType);
		}
		// TODO: else it is not handled, or not a type: the alias is of the unknown type (GetTypeTypes)
	}

	OutHandle.Finalize(MoveTemp(Result));
}

bool HasTypeDependencies(EDeclarationKind Kind)
{
	return Kind == EDeclarationKind::Function || Kind == EDeclarationKind::TypeDefinition || Kind == EDeclarationKind::TypeAlias;
}

namespace
{
// A name of a type expression, and the scope the expression looks it up from
struct FTypeName
{
	TQueryHandle<FScope> Scope;
	uLang::CUTF8String Name;

	// With a qualifier or a context: the identifier, which is looked up by itself. Null of a plain name.
	const VerseInc::CExprIdentifierUnresolved* Identifier = nullptr;
};

// The names of the type expressions of one definition, each with the scope AnalyzeTypeExpression and AnalyzeFunctionSignature
// look it up from
struct FTypeNameWalk
{
	IQueryContext& Context;
	const FTypeDeclarationWords& Words;

	// The definition
	const SAstNodeRef& Root;

	TArray<FTypeName> Names;

	// Of a definition, a function's or a parameter's: the name it defines is no use of a name, and its value is not read to know a type
	void AddDefinitionTypeNames(const VerseInc::CExprDefinition& Definition, const TQueryHandle<FScope>& Scope)
	{
		const VerseInc::CExpressionBase* Defined = Definition.Element().Get();
		if (Defined != nullptr && Defined->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(*Defined);
			if (Invocation.GetArgument())
			{
				AddTypeNames(*Invocation.GetArgument(), Scope);
			}
			Defined = Invocation.GetCallee().Get();
		}
		if (Defined != nullptr && Defined->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// The context of `(X:t).F()`
			Defined->VisitChildrenLambda([this, &Scope](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
			{
				AddTypeNames(Child, Scope);
			});
		}
		else if (Defined != nullptr)
		{
			AddTypeNames(*Defined, Scope);
		}
		if (Definition.ValueDomain())
		{
			AddTypeNames(*Definition.ValueDomain(), Scope);
		}
	}

	// Of a function that is written in Scope, a function definition or the function of a `type{..}`: the names of its signature
	// are looked up from its own scope, as AnalyzeFunctionSignature does
	void AddFunctionTypeNames(const VerseInc::CExprDefinition& Definition, const TQueryHandle<FScope>& Scope)
	{
		AddDefinitionTypeNames(Definition, GetFunctionScope(Context, MakeAstNodeRef(Root, Definition), Scope));
	}

	// Adds the names under Node that AnalyzeTypeExpression and AnalyzeFunctionSignature may resolve from Scope: every
	// identifier that is not the name of a definition or in its value, with those of its qualifier and context. No fewer than
	// they resolve.
	void AddTypeNames(const VerseInc::CAstNode& Node, const TQueryHandle<FScope>& Scope)
	{
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			AddDefinitionTypeNames(static_cast<const VerseInc::CExprDefinition&>(Node), Scope);
			return;
		}
		if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprMacroCall&>(Node).Name(), Words.TypeMacro))
		{
			// The function of `type{_(..):t}` is a scope of its own (AnalyzeFunctionType)
			for (const VerseInc::CExprMacroCall::CClause& Clause : static_cast<const VerseInc::CExprMacroCall&>(Node).Clauses())
			{
				for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : Clause.Exprs())
				{
					const bool bFunction = Expr->GetNodeType() == VerseInc::EAstNodeType::Definition && static_cast<const VerseInc::CExprDefinition&>(*Expr).Element()
						&& static_cast<const VerseInc::CExprDefinition&>(*Expr).Element()->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation;
					if (bFunction)
					{
						AddFunctionTypeNames(static_cast<const VerseInc::CExprDefinition&>(*Expr), Scope);
					}
					else
					{
						AddTypeNames(*Expr, Scope);
					}
				}
			}
			return;
		}
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node);
			const uLang::CUTF8String Name(Identifier._Symbol.GetText());
			if (Identifier.Context() || Identifier.Qualifier())
			{
				Names.Add(FTypeName{Scope, Name, &Identifier});
			}
			else if (!Names.ContainsByPredicate([&Scope, &Name](const FTypeName& TypeName) { return TypeName.Identifier == nullptr && TypeName.Scope == Scope && TypeName.Name == Name; }))
			{
				Names.Add(FTypeName{Scope, Name});
			}
		}
		Node.VisitChildrenLambda([this, &Scope](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			AddTypeNames(Child, Scope);
		});
	}
};

// The strongly connected components of what definitions name, by Tarjan's algorithm
struct FRingSearch
{
	// Per definition, the indices of those it names
	const TArray<TArray<int32>>& References;

	// Per definition: the order it was reached in, INDEX_NONE if it was not yet, and the lowest of those reached from it
	TArray<int32> Numbers;
	TArray<int32> LowLinks;
	int32 NextNumber = 0;

	// The definitions reached whose component is not complete
	TArray<int32> Stack;
	TArray<bool> OnStack;

	// Per definition, the index in Components of its component
	TArray<int32> ComponentIndices;
	TArray<TArray<int32>> Components;

	explicit FRingSearch(const TArray<TArray<int32>>& InReferences)
		: References(InReferences)
	{
		Numbers.Init(INDEX_NONE, References.Num());
		LowLinks.Init(INDEX_NONE, References.Num());
		OnStack.Init(false, References.Num());
		ComponentIndices.Init(INDEX_NONE, References.Num());
		for (int32 Definition = 0; Definition < References.Num(); ++Definition)
		{
			if (Numbers[Definition] == INDEX_NONE)
			{
				StrongConnect(Definition);
			}
		}
	}

	void StrongConnect(int32 Definition)
	{
		Numbers[Definition] = LowLinks[Definition] = NextNumber++;
		Stack.Add(Definition);
		OnStack[Definition] = true;

		for (const int32 Reference : References[Definition])
		{
			if (Numbers[Reference] == INDEX_NONE)
			{
				StrongConnect(Reference);
				LowLinks[Definition] = FMath::Min(LowLinks[Definition], LowLinks[Reference]);
			}
			else if (OnStack[Reference])
			{
				LowLinks[Definition] = FMath::Min(LowLinks[Definition], Numbers[Reference]);
			}
		}

		if (LowLinks[Definition] == Numbers[Definition])
		{
			const int32 ComponentIndex = Components.AddDefaulted();
			int32 Member = INDEX_NONE;
			do
			{
				Member = Stack.Pop();
				OnStack[Member] = false;
				ComponentIndices[Member] = ComponentIndex;
				Components[ComponentIndex].Add(Member);
			} while (Member != Definition);
			Components[ComponentIndex].Sort();
		}
	}
};
} // namespace

void ProjectTypeDependenciesQuery(IQueryContext& Context, TOutputHandle<FProjectTypeDependencies> OutHandle, TQueryHandle<FDesugaredProject> Project)
{
	const FTypeDeclarationWords& Words = *Context.GetQueryData<FTypeDeclarationWords>();

	TArray<TQueryHandle<FDefinition>> Definitions;
	for (const TQueryHandle<FModuleMembers>& Members : GetProjectModuleMembers(Context, Project))
	{
		for (const FModuleMember& Member : Members.Get()->Members)
		{
			for (const TQueryHandle<FDefinition>& Definition : Member.Declarations)
			{
				if (HasTypeDependencies(Definition.Get()->Kind))
				{
					Definitions.Add(Definition);
				}
			}
		}
	}
	Algo::Sort(Definitions);

	// What the type expressions of each name, resolved as AnalyzeTypeExpression resolves a name
	TArray<TArray<int32>> References;
	References.SetNum(Definitions.Num());
	for (int32 DefinitionIndex = 0; DefinitionIndex < Definitions.Num(); ++DefinitionIndex)
	{
		const FDefinition& Declaration = *Definitions[DefinitionIndex].Get();

		FTypeNameWalk Walk{Context, Words, Declaration.Node};
		if (Declaration.Kind == EDeclarationKind::Function)
		{
			// The signature, which FunctionSignatureQuery analyzes in the function's scope
			const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
			check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
			Walk.AddFunctionTypeNames(static_cast<const VerseInc::CExprDefinition&>(*Node), Declaration.Scope);
		}
		else if (const VerseInc::CExpressionBase* Aliased = GetAliasedExpression(Declaration, Words))
		{
			// What DeclaredTypeQuery asks the type of. Of a class or enum it reads nothing.
			Walk.AddTypeNames(*Aliased, Declaration.Scope);
		}

		for (const FTypeName& TypeName : Walk.Names)
		{
			const FIdentifierLookup Lookup = TypeName.Identifier != nullptr ? LookupIdentifier(Context, TypeName.Scope, *TypeName.Identifier) : LookupName(Context, TypeName.Scope, TypeName.Name);
			if (Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::Definition)
			{
				// A built-in definition or a module is none of Definitions
				const int32 ReferenceIndex = Algo::BinarySearch(Definitions, Lookup.Resolved.Definition);
				if (ReferenceIndex != INDEX_NONE)
				{
					References[DefinitionIndex].AddUnique(ReferenceIndex);
				}
			}
		}
		References[DefinitionIndex].Sort();
	}

	const FRingSearch Rings(References);

	FProjectTypeDependencies Result;
	for (int32 DefinitionIndex = 0; DefinitionIndex < Definitions.Num(); ++DefinitionIndex)
	{
		if (References[DefinitionIndex].IsEmpty())
		{
			continue;
		}

		FTypeDependencies Dependencies;
		for (const int32 ReferenceIndex : References[DefinitionIndex])
		{
			Dependencies.References.Add(Definitions[ReferenceIndex]);
		}

		// A component of one is a ring only if the definition names itself
		const TArray<int32>& Component = Rings.Components[Rings.ComponentIndices[DefinitionIndex]];
		if (Component.Num() > 1 || References[DefinitionIndex].Contains(DefinitionIndex))
		{
			for (const int32 MemberIndex : Component)
			{
				Dependencies.Ring.Add(Definitions[MemberIndex]);
			}
		}

		const TOutputHandle<FTypeDependencies> Handle = Context.CreateHandle<FTypeDependencies>(FTypeDependenciesKey{Definitions[DefinitionIndex]});
		Handle.Finalize(MoveTemp(Dependencies));
		Result.Definitions.Add(FDefinitionTypeDependencies{Definitions[DefinitionIndex], Handle});
	}

	OutHandle.Finalize(MoveTemp(Result));
}

void TypeDependenciesQuery(IQueryContext& Context, TOutputHandle<FTypeDependencies> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FProjectTypeDependencies& All = *Context.Execute(ProjectTypeDependenciesQuery, Project).Get();
	const int32 Index = Algo::BinarySearchBy(All.Definitions, Definition, &FDefinitionTypeDependencies::Definition);
	if (Index == INDEX_NONE)
	{
		OutHandle.Finalize(FTypeDependencies());
	}
	else
	{
		OutHandle.FinalizeForward(All.Definitions[Index].Dependencies);
	}
}
