// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypeDeclarationQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/BuildQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/SeveralDefinitionsAnalysis.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Algo/BinarySearch.h"
#include "Algo/Sort.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Tuple.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - a definition whose name has a context, as `X.c := class{}`, is not handled
// 3 - a type alias asks for what it names with no walk of the source first: a ring is cut where a name is used (TypeDependenciesQuery)
// 4 - a class or enum macro whose clauses ValidateMacroForm rejects is not handled
// 5 - what a type alias names is analyzed in the scope the alias is written in
// 6 - which definition a member is comes from GetDefinitionKind
// 7 - a type alias whose value is a definition is not handled from the upload version that makes it an error
// 8 - a type alias has the handle of the type expression of its value, and reports a value that is no type
// 9 - a type alias of a value that is no type is an alias of the unknown type
// 10 - a union
// 11 - a `castable_subtype` family or `generator` call in a module or snippet is a type alias
// 12 - a union is of UnionTypeQuery
// 13 - a type alias of a function in type position is reported, and is of the function's parameters and of what it returns
// 14 - the definition of a scoped access level is a class
static constexpr uint32 GDeclaredTypeQueryVersion = 14;

// Of GetDefinitionKind and the functions that say which macro makes a definition
// 1 - initial version
// 2 - a union and a variant of one have their kind
// 3 - the union macro that is the body of a function with no return type
// 4 - `var F()` with a return type is a function
// 5 - the names of the operators
static constexpr uint32 GTypeDeclarationWordsVersion = 5;

// 1 - initial version
// 2 - names are looked up from the scope each definition is written in
// 3 - has the definitions of the modules `module{..}` definitions make
// 4 - takes and outputs handles of DefinitionQuery, each an FDefinition
// 5 - a name in a function's signature is looked up from the function's scope
// 6 - a name used in a scope that a `using` that is not handled adds to names no definition
// 7 - an identifier with a qualifier or a context names what LookupIdentifier says
// 8 - a data definition of a module is one of the definitions: the names of its value domain
// 9 - the class of a parametric type is followed, the value domains and signatures of its members; outputs the uses that
//     close a ring, by the order of the source, and the rings through such a class
// 10 - a `castable_subtype` family or `generator` call that is a type alias has the references of one
// 11 - the union of a parametric type is followed, the value domains of its variants
// 12 - the body of a function with no return type that is no class is followed: the function's signature reads it
// 13 - a constructor function names what the name of the archetype its body is names
// 14 - a name that means several definitions names those whose type is read to know what it means, and the one it means
// 15 - a definition written in a type of a module's definition is named by that definition
// 16 - the functions whose class or union is in the ring of the class or union of a parametric type, the super types of
//      the classes followed too
// 17 - a name that means a variant of a union names what the value domains of the union's variants name
// 18 - of the functions whose class or union is in the ring of that of a parametric type, those in it with no signature
//      of a method followed
// 19 - the functions whose class or union is in the ring of that of a parametric type are those of a ring with no data
// 20 - the order the legacy compiler comes to the two functions of a ring of bodies, where it is known
// 21 - the functions whose classes are super types of each other, and no order of the functions of a ring
// 22 - a name that means several functions names each of them
// 23 - the signature of `var F()` is followed as any function's
// 24 - a super type that is a call of a name that means several functions is of those the count of its arguments leaves
// 25 - arithmetic names the functions with the operator's name
// 26 - a constructor function whose body is the archetype of a call, `c(int){..}`, names what the call does
// 27 - the functions whose class or super types a definition leads to and that lead back to it
static constexpr uint32 GTypeDependenciesQueryVersion = 27;

// 1 - initial version
static constexpr uint32 GMemberTypeReadsQueryVersion = 1;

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

	// `union`
	uLang::CUTF8String UnionMacro;

	FOperatorNames Operators;

	// The Verse version from which the fields of a struct must be public
	uint32 StructFieldsMustBePublicVersion = 0;
};
NESS_REFLECT_STRUCT(, FTypeDeclarationWords, void, ClassMacros, EnumMacro, TypeMacro, ScopedMacro, ModuleMacro, UnionMacro, Operators, StructFieldsMustBePublicVersion);

// From the reserved symbols, the upload version tests (UploadedAtFNVersion.h) and the Verse versions (VerseVersion.h) of the
// legacy compiler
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
	Words.UnionMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Union));
	Words.Operators = MakeOperatorNames();

	// DisallowDefinitionAsTypeAliasValue

	Words.StructFieldsMustBePublicVersion = VerseLegacy::Verse::Version::StructFieldsMustBePublic;

	return Words;
}

void AddTypeDeclarationWords(FQueryRegistration& Registration)
{
	Registration.AddVersion(GTypeDeclarationWordsVersion)
		.AddData(MakeTypeDeclarationWords());
}

static void RegisterTypeDeclarationQueries(IQuerySession& Session)
{
	AddTypeDeclarationWords(Session.RegisterQuery(&DeclaredTypeQuery, "DeclaredTypeQuery")
		.AddVersion(GDeclaredTypeQueryVersion));
	FQueryRegistration& ProjectTypeDependencies = Session.RegisterQuery(&ProjectTypeDependenciesQuery, "ProjectTypeDependenciesQuery")
		.AddVersion(GTypeDependenciesQueryVersion);
	AddIdentifierLookup(ProjectTypeDependencies);
	AddFunctionSignatureAnalysis(ProjectTypeDependencies);
	Session.RegisterQuery(&TypeDependenciesQuery, "TypeDependenciesQuery")
		.AddVersion(GTypeDependenciesQueryVersion);
	AddIdentifierLookup(Session.RegisterQuery(&MemberTypeReadsQuery, "MemberTypeReadsQuery")
		.AddVersion(GMemberTypeReadsQueryVersion));
}
static const FQueryRegistrar GTypeDeclarationQueriesRegistrar(&RegisterTypeDeclarationQueries);

bool DefinesNoType(EDeclarationKind Kind)
{
	// TODO: a parametric type `c(t:type) := class{}` is a function (AnalyzeFunctionDefinition)
	// An enumerator and a variant of a union are values: ErrSemantic_ExpectedType (GetTypeTypes of a CExprEnumLiteral and of a
	// CExprUnionLiteral)
	return Kind == EDeclarationKind::Data || Kind == EDeclarationKind::Function || Kind == EDeclarationKind::Import || Kind == EDeclarationKind::Enumerator
		|| Kind == EDeclarationKind::UnionVariant;
}

// The value of a declaration that defines a type, null if it defines none or is not handled
static const VerseInc::CExpressionBase* GetTypeDefinitionValue(const FDefinition& Declaration)
{
	if (DefinesNoType(Declaration.Kind))
	{
		return nullptr;
	}
	if (Declaration.Kind == EDeclarationKind::TypeUnlessDefined || Declaration.Kind == EDeclarationKind::TypeIfGenerators)
	{
		// A `castable_subtype` family or `generator` call. In a module or snippet it is a type alias whichever way
		// AnalyzeDefinition takes it, by its IsBuiltIn and EnableGenerators tests: AnalyzeTypeDefinition, which goes on to
		// AnalyzeTypeAlias, or AnalyzeTypeAlias as a definition with no value domain (LSA:21314-21381, 22612-22682).
		if (!IsModuleOrSnippet(*Declaration.Scope.Get()))
		{
			// TODO: in a class it is an error or data, by those tests
			return nullptr;
		}
	}
	else if (Declaration.Kind != EDeclarationKind::TypeDefinition && Declaration.Kind != EDeclarationKind::TypeAlias)
	{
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
		// TODO: AnalyzeTypeAlias, which a TypeAlias declaration goes to, has no test of `var`, `(Lhs).Name` and a value
		// domain as AnalyzeTypeDefinition has: what it does with these is not handled. And a live type.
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
	if (Declaration.Kind == EDeclarationKind::UnionVariant)
	{
		// As CreateVariant (LSA:7176)
		OutKind = EDefinitionKind::UnionVariant;
		return true;
	}

	if (IsGeneratedLocal(Declaration))
	{
		// As CreateDataDefinition of a generated symbol (AnalyzeDataDefinition, LSA:21659; AnalyzeFilterExpressionAst, LSA:18876)
		OutKind = EDefinitionKind::Data;
		return true;
	}

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	if (Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::MacroCall && Declaration.Kind == EDeclarationKind::Data)
	{
		// As CreateDataDefinition of the value of a `case` (AnalyzeMacroCall_Case, LSA:18043)
		OutKind = EDefinitionKind::Data;
		return true;
	}
	if (Node == nullptr || Node->GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return false;
	}
	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Node);
	const VerseInc::CExprIdentifierUnresolved* Name = GetDefinedName(Definition);

	if (Declaration.Kind == EDeclarationKind::Function)
	{
		// `var F()` is an error, and a function all the same (AnalyzeFunctionDefinition)
		// TODO: `var F()` with no return type, and a live function
		OutKind = EDefinitionKind::Function;
		return !Declaration.bLive && (!Declaration.bVar || Definition.ValueDomain());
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

	if (Declaration.bLive || !IsTypeDefinitionLhsDefineable(Declaration, Definition))
	{
		// TODO: AnalyzeTypeAlias has no test of `var`, `(Lhs).Name` and a value domain as AnalyzeTypeDefinition has
		// (LSA:22616-22623), which makes no definition of one: what it does with these is not handled. A `castable_subtype`
		// family or `generator` call goes to one or the other, or with a value domain is data, by what is in scope and the
		// package's upload version: ModuleMembersQuery and TypeMembersQuery leave out the one they know to be a type, and
		// a lookup of the name of any other is not handled. And a live type.
		return false;
	}

	// With none of those, a `castable_subtype` family or `generator` call is a type alias whichever way AnalyzeDefinition takes
	// it: AnalyzeTypeDefinition, or AnalyzeTypeAlias as a definition with no value domain at module scope
	const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration);
	if (MacroCall == nullptr || VerseInc::IsPlainIdentifier(*MacroCall->Name(), Words.TypeMacro))
	{
		if (IsDefinitionAsTypeAliasValue(Declaration, GetUploadedAtFNVersion(*Declaration.Scope.Get())))
		{
			// ErrSemantic_Unsupported, "The value of a type alias can't be a definition.", as `s := r := struct{}`
			// (AnalyzeTypeAlias), which makes no definition: DefinitionNameQuery reports it, and a module has no member of it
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

	if (VerseInc::IsPlainIdentifier(*MacroCall->Name(), Words.UnionMacro))
	{
		// Only where the build has unions, which the caller says
		// TODO: an error and no union where the macro is not of one clause (AnalyzeMacroCall_Union, LSA:7084-7087): a lookup
		// finds the member, the legacy compiler nothing
		OutKind = EDefinitionKind::Union;
		return true;
	}
	return false;
}

bool GetDefinitionKind(IQueryContext& Context, const FDefinition& Definition, EDefinitionKind& OutKind)
{
	if (!GetDefinitionKind(Definition, *Context.GetQueryData<FTypeDeclarationWords>(), OutKind))
	{
		return false;
	}

	// `union` is the word of a macro only where the build has unions (AnalyzeIdentifier, LSA:14726)
	return OutKind != EDefinitionKind::Union || Context.Execute(BuildSettingsQuery).Get()->bEnableUnions;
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

EDefinitionMacro GetDefinitionMacro(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall)
{
	const FTypeDeclarationWords& Words = *Context.GetQueryData<FTypeDeclarationWords>();
	const VerseInc::CExpressionBase& Name = *MacroCall.Name();
	const int32 ClassMacro = Words.ClassMacros.IndexOfByPredicate([&Name](const uLang::CUTF8String& Word) { return VerseInc::IsPlainIdentifier(Name, Word); });
	if (ClassMacro != INDEX_NONE)
	{
		static constexpr EDefinitionMacro ClassMacros[] = {EDefinitionMacro::Class, EDefinitionMacro::Struct, EDefinitionMacro::Interface};
		return ClassMacros[ClassMacro];
	}
	if (VerseInc::IsPlainIdentifier(Name, Words.EnumMacro))
	{
		return EDefinitionMacro::Enum;
	}
	if (VerseInc::IsPlainIdentifier(Name, Words.ModuleMacro))
	{
		return EDefinitionMacro::Module;
	}
	if (VerseInc::IsPlainIdentifier(Name, Words.UnionMacro) && Context.Execute(BuildSettingsQuery).Get()->bEnableUnions)
	{
		return EDefinitionMacro::Union;
	}
	return EDefinitionMacro::None;
}

bool AreStructFieldsPublicAtVerseVersion(IQueryContext& Context, uint32 VerseVersion)
{
	return VerseVersion >= Context.GetQueryData<FTypeDeclarationWords>()->StructFieldsMustBePublicVersion;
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

// The `scoped` macro that is the value of Declaration, null if AnalyzeMacroCall_Scoped makes no class of it
static const VerseInc::CExprMacroCall* GetScopedMacroCall(const FDefinition& Declaration, const FTypeDeclarationWords& Words)
{
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (GetTypeDefinitionValue(Declaration) == nullptr || !GetDefinitionKind(Declaration, Words, Kind) || Kind != EDefinitionKind::Class)
	{
		return nullptr;
	}
	const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration);
	return VerseInc::IsPlainIdentifier(*MacroCall->Name(), Words.ScopedMacro) && VerseInc::ValidateMacroForm(*MacroCall, VerseInc::ESimpleMacroForm::m1)
		&& MacroCall->Clauses()[0].Exprs().Num() > 0 ? MacroCall : nullptr;
}

const VerseInc::CExprMacroCall* GetScopedMacroCall(IQueryContext& Context, const FDefinition& Definition)
{
	// As AnalyzeTypeDefinition, which refuses a type outside a module or snippet (LSA:22394-22400)
	if (!IsSourceMember(Definition) || Definition.Kind != EDeclarationKind::TypeDefinition || !IsModuleOrSnippet(*Definition.Scope.Get()))
	{
		return nullptr;
	}
	return GetScopedMacroCall(Definition, *Context.GetQueryData<FTypeDeclarationWords>());
}

const VerseInc::CExprMacroCall* GetUnionMacroCall(IQueryContext& Context, const FDefinition& Definition)
{
	// As AnalyzeTypeDefinition and AnalyzeMacroCall_Union, which refuse one outside a module or snippet (LSA:22394-22400,
	// 7106-7110), but the body of a function of a module or snippet that has no return type: a parametric type (LSA:7096-7105)
	if (!IsSourceMember(Definition) || !IsModuleOrSnippet(*Definition.Scope.Get()))
	{
		return nullptr;
	}

	const VerseInc::CExprMacroCall* MacroCall = nullptr;
	if (Definition.Kind == EDeclarationKind::Function)
	{
		// The body of a function with no return type is analyzed as the value of a definition (LSA:10193-10196)
		const VerseInc::CExpressionBase* Node = Definition.Node.Get();
		check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
		const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);
		if (Definition.bVar || Definition.bLive || DefinitionNode.ValueDomain() || !DefinitionNode.Value() || DefinitionNode.Value()->GetNodeType() != VerseInc::EAstNodeType::MacroCall)
		{
			return nullptr;
		}
		MacroCall = static_cast<const VerseInc::CExprMacroCall*>(DefinitionNode.Value().Get());
		if (GetDefinitionMacro(Context, *MacroCall) != EDefinitionMacro::Union)
		{
			return nullptr;
		}
	}
	else
	{
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (Definition.Kind != EDeclarationKind::TypeDefinition || GetTypeDefinitionValue(Definition) == nullptr || !GetDefinitionKind(Context, Definition, Kind) || Kind != EDefinitionKind::Union)
		{
			return nullptr;
		}
		MacroCall = GetTypeMacroCall(Definition);
	}
	return VerseInc::ValidateMacroForm(*MacroCall, VerseInc::ESimpleMacroForm::m1) ? MacroCall : nullptr;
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
	FGlitchList Glitches;
	const VerseInc::CExpressionBase* Value = GetTypeDefinitionValue(Declaration);
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (Value == nullptr || !GetDefinitionKind(Declaration, Words, Kind))
	{
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	FTypeDefinition TypeDefinition;
	TypeDefinition.Declaration = Definition;

	if (Kind == EDefinitionKind::Class)
	{
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Declaration, Words, ClassKind) == nullptr && GetScopedMacroCall(Declaration, Words) == nullptr)
		{
			// Of a macro of the wrong form AnalyzeMacroCall_Class and AnalyzeMacroCall_Scoped make no class
			OutHandle.Finalize(MoveTemp(Result));
			return;
		}
		// As CScope::CreateClass in AnalyzeMacroCall_Class, which makes the class and its negative class, and CClass::GetTypeType.
		// A scoped access level is a class too (CreateNewScopedAttributeClass, LSA:8238-8244).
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
	else if (Kind == EDefinitionKind::Union)
	{
		if (GetUnionMacroCall(Context, Declaration) == nullptr)
		{
			// AnalyzeMacroCall_Union makes no union
			OutHandle.Finalize(MoveTemp(Result));
			return;
		}
		// As CScope::CreateUnion in AnalyzeMacroCall_Union, and the Union case of AnalyzeIdentifier (LSA:13810-13818): the
		// union, twice
		Result.Kind = ETypeExpressionKind::IsType;
		Result.PositiveType = Context.Execute(UnionTypeQuery, TypeDefinition, false, FTypeVariableSubstitutionList());
		Result.NegativeType = Result.PositiveType;
	}
	else if (Kind == EDefinitionKind::TypeAlias)
	{
		// As the Deferred_Type task of AnalyzeTypeAlias
		Result.Aliased = Context.Execute(TypeExpressionQuery, Project, Declaration.Scope, MakeAstNodeRef(Declaration.Node, *Value));
		const FTypeExpression& AliasedType = *Result.Aliased.Get();
		if (AliasedType.Kind == ETypeExpressionKind::NotType)
		{
			// As GetTypeTypes: what is no type is reported, and the alias is of the unknown type
			ReportExpectedType(Glitches, *Value, AliasedType);
			Result.Kind = ETypeExpressionKind::IsType;
			Result.NegativeType = Context.Execute(AliasTypeQuery, TypeDefinition, Context.Execute(GlobalTypeQuery, ETypeKind::Unknown));
			Result.PositiveType = Result.NegativeType;
		}
		if (AliasedType.Kind == ETypeExpressionKind::IsFunction)
		{
			// As GetTypeTypes of a function: reported, and the alias is of the type of its parameters and of what it returns
			ReportExpectedType(Glitches, *Value, AliasedType);
		}
		if (AliasedType.Kind == ETypeExpressionKind::IsType || AliasedType.Kind == ETypeExpressionKind::IsFunction)
		{
			// As CTypeAlias::InitType: one alias type if the two types are one, as the same arguments give the same handle
			Result.Kind = ETypeExpressionKind::IsType;
			Result.NegativeType = Context.Execute(AliasTypeQuery, TypeDefinition, AliasedType.NegativeType);
			Result.PositiveType = Context.Execute(AliasTypeQuery, TypeDefinition, AliasedType.PositiveType);
		}
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

bool HasTypeDependencies(EDeclarationKind Kind)
{
	return Kind == EDeclarationKind::Function || Kind == EDeclarationKind::TypeDefinition || Kind == EDeclarationKind::TypeAlias || Kind == EDeclarationKind::Data
		|| Kind == EDeclarationKind::TypeUnlessDefined || Kind == EDeclarationKind::TypeIfGenerators;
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

	// The definitions written in the types walked that are declarations of a module, each a use of what it defines
	TArray<TQueryHandle<FDefinition>> Declarations;

	// The names the expression being walked defines itself, which a lookup from the scope of the walk does not find: left out
	TArray<uLang::CUTF8String> DefinedNames;

	// In the class of a parametric type: a function's own scope is in the class's, which is not read
	bool bInClassOfFunction = false;

	// The names the definitions under Node define, but for those of a `type{..}` under it, which are of that expression
	void AddDefinedNames(const VerseInc::CAstNode& Node)
	{
		if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprMacroCall&>(Node).Name(), Words.TypeMacro))
		{
			return;
		}
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Node);
			const VerseInc::CExpressionBase* Defined = Definition.Element().Get();
			if (Defined != nullptr && Defined->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
			{
				Defined = static_cast<const VerseInc::CExprInvocation&>(*Defined).GetCallee().Get();
			}
			if (Defined != nullptr && Defined->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				DefinedNames.Add(uLang::CUTF8String(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Defined)._Symbol.GetText()));
			}

			// What is under a definition is not of the expression: the parameters of a parameter that is a function, a value
			return;
		}
		Node.VisitChildrenLambda([this](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			AddDefinedNames(Child);
		});
	}

	// Of a definition, a function's or a parameter's: the name it defines is no use of a name, and its value is not read to know a type
	void AddDefinitionTypeNames(const VerseInc::CExprDefinition& Definition, const TQueryHandle<FScope>& Scope)
	{
		const VerseInc::CExpressionBase* Defined = Definition.Element().Get();
		if (const VerseInc::CExprInvocation* FunctionInvocation = GetFunctionInvocation(Definition))
		{
			Defined = FunctionInvocation;
		}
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
	// are looked up from its own scope, as AnalyzeFunctionSignature does. In the class of a parametric type they are looked up
	// from Scope, with the names its parameters and type variables define left out.
	void AddFunctionTypeNames(const VerseInc::CExprDefinition& Definition, const TQueryHandle<FScope>& Scope)
	{
		if (!bInClassOfFunction)
		{
			AddDefinitionTypeNames(Definition, GetFunctionScope(Context, MakeAstNodeRef(Root, Definition), Scope));
			return;
		}
		const int32 NumDefinedNames = DefinedNames.Num();
		const VerseInc::CExprInvocation* Invocation = GetFunctionInvocation(Definition);
		if (const VerseInc::CExpressionBase* Arguments = Invocation != nullptr ? Invocation->GetArgument().Get() : nullptr)
		{
			AddDefinedNames(*Arguments);
		}
		AddDefinitionTypeNames(Definition, Scope);
		DefinedNames.SetNum(NumDefinedNames);
	}

	// Of ClassMacro, the class that is the body of a function with no return type: the names of the value domains and
	// signatures of its members, which the legacy compiler analyzes where the function is first used (AnalyzeClass,
	// StrongConnectFunctionVertex). From the function's scope, and not the class's: what a class has of a name is by its super
	// types, which are types. A name that means a definition of a module means it from either. Without bSignatures the
	// signatures of the methods are left out: the legacy compiler analyzes one with the method as the function of its context,
	// and a call there does not put the class's function in the ring of the callee (Instantiate).
	// TODO: the super types of the class, whose task the legacy compiler runs where the function is used after that (Instantiate)
	// TODO: one finder with MayBeUsedInBody of FunctionSignatureQueries.cpp, which follows the names of the same body
	void AddClassTypeNames(const VerseInc::CExprMacroCall& ClassMacro, const TQueryHandle<FScope>& FunctionScope, bool bSignatures)
	{
		TGuardValue<bool> InClassGuard(bInClassOfFunction, true);
		for (const uLang::TSRef<VerseInc::CExpressionBase>& Member : ClassMacro.Clauses()[ClassMacro.Clauses().Num() - 1].Exprs())
		{
			if (Member->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				continue;
			}
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Member);
			if (GetFunctionInvocation(Definition) != nullptr)
			{
				if (bSignatures)
				{
					AddFunctionTypeNames(Definition, FunctionScope);
				}
			}
			else
			{
				AddDefinitionTypeNames(Definition, FunctionScope);
			}
		}
	}

	// The names of the value domains of the variants of the union that is the body of a function with no return type, which
	// its body's task analyzes in the union's scope (the Deferred_Type task of AnalyzeMacroCall_Union, run where it is made)
	void AddUnionTypeNames(const VerseInc::CExprMacroCall& UnionMacro, const TQueryHandle<FScope>& UnionScope)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& Member : UnionMacro.Clauses()[0].Exprs())
		{
			if (Member->GetNodeType() == VerseInc::EAstNodeType::Definition && static_cast<const VerseInc::CExprDefinition&>(*Member).ValueDomain())
			{
				AddTypeNames(*static_cast<const VerseInc::CExprDefinition&>(*Member).ValueDomain(), UnionScope);
			}
		}
	}

	// Adds the names under Node that AnalyzeTypeExpression and AnalyzeFunctionSignature may resolve from Scope: every
	// identifier that is not the name of a definition or in its value, with those of its qualifier and context. No fewer than
	// they resolve.
	void AddTypeNames(const VerseInc::CAstNode& Node, const TQueryHandle<FScope>& Scope)
	{
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Node);
			AddDefinitionTypeNames(Definition, Scope);

			// A definition written in a type of a module or snippet is a member of it, and the type may be the one it defines
			const SAstNodeRef DefinitionNode = MakeAstNodeRef(Root, Definition);
			if (!bInClassOfFunction && IsModuleOrSnippet(*Scope.Get()) && IsDeclarationInType(Context, Scope, DefinitionNode))
			{
				Declarations.AddUnique(Context.Execute(DefinitionQuery, DefinitionNode, TLazyQueryHandle<FScope>(Scope), EDefinitionSite::Member));
			}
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
						// `type{X:int where X >= 0}` defines X
						const int32 NumDefinedNames = DefinedNames.Num();
						AddDefinedNames(*Expr);
						AddTypeNames(*Expr, Scope);
						DefinedNames.SetNum(NumDefinedNames);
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
			else if (!DefinedNames.Contains(Name))
			{
				AddPlainName(Name, Scope);
			}
		}
		// Arithmetic is a call of the functions with the operator's name: the analysis of a type reads their signatures to
		// know whether it is a value (IsValueInTypePosition)
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_BinaryArithmetic)
		{
			AddPlainName(Words.Operators.Arithmetic[static_cast<int32>(static_cast<const VerseInc::CExprBinaryArithmetic&>(Node).Op())], Scope);
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
		{
			AddPlainName(Words.Operators.Negate, Scope);
		}
		Node.VisitChildrenLambda([this, &Scope](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			AddTypeNames(Child, Scope);
		});
	}

	void AddPlainName(const uLang::CUTF8String& Name, const TQueryHandle<FScope>& Scope)
	{
		if (!Names.ContainsByPredicate([&Scope, &Name](const FTypeName& TypeName) { return TypeName.Identifier == nullptr && TypeName.Scope == Scope && TypeName.Name == Name; }))
		{
			Names.Add(FTypeName{Scope, Name});
		}
	}
};

// What the names of Walk mean, resolved as AnalyzeTypeExpression resolves a name
static TArray<TQueryHandle<FDefinition>> GetNamedDefinitions(IQueryContext& Context, const FTypeNameWalk& Walk)
{
	TArray<TQueryHandle<FDefinition>> Named;
	for (const FTypeName& TypeName : Walk.Names)
	{
		const FIdentifierLookup Lookup = TypeName.Identifier != nullptr ? LookupIdentifier(Context, TypeName.Scope, *TypeName.Identifier, &LookupName) : LookupName(Context, TypeName.Scope, TypeName.Name);
		if (Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::Definition)
		{
			Named.AddUnique(Lookup.Resolved.Definition);
		}
		else if (Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::MoreThanOne)
		{
			// Of several definitions: those whose type is read to know what the name means, and the one it then means
			TArray<EDefinitionKind> Kinds;
			if (GetSeveralDefinitionKinds(Context, Lookup.Resolved.Definitions, Kinds))
			{
				for (const int32 Candidate : GetTypeNameCandidates(Kinds))
				{
					Named.AddUnique(Lookup.Resolved.Definitions[Candidate]);
				}

				// Of functions alone each: a call of the name reads the parameters of each to choose one (ResolveOverloads)
				if (!Kinds.ContainsByPredicate([](EDefinitionKind Kind) { return Kind != EDefinitionKind::Function; }))
				{
					for (const TQueryHandle<FDefinition>& Function : Lookup.Resolved.Definitions)
					{
						Named.AddUnique(Function);
					}
				}
			}
		}
	}
	for (const TQueryHandle<FDefinition>& Declaration : Walk.Declarations)
	{
		Named.AddUnique(Declaration);
	}
	return Named;
}

// Whether Parameter, a parameter of a function as it is written, is a type parameter `t:type`: a name with no default
// whose value domain is the name of a built-in alias of a type of types
static bool IsPlainTypeParameter(IQueryContext& Context, const TQueryHandle<FScope>& FunctionScope, const VerseInc::CExpressionBase& Parameter)
{
	if (Parameter.GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return false;
	}
	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Parameter);
	if (!Definition.Element() || Definition.Element()->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Definition.Value()
		|| !Definition.ValueDomain() || Definition.ValueDomain()->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return false;
	}
	const VerseInc::CExprIdentifierUnresolved& TypeName = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Definition.ValueDomain());
	if (TypeName.Context() || TypeName.Qualifier())
	{
		return false;
	}
	const FIdentifierLookup Lookup = LookupName(Context, FunctionScope, uLang::CUTF8String(TypeName._Symbol.GetText()));
	if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Definition || !IsBuiltIn(*Lookup.Resolved.Definition.Get()))
	{
		return false;
	}
	const FBuiltInDefinition& BuiltIn = *Lookup.Resolved.Definition.Get()->BuiltIn.Get();
	return BuiltIn.Kind == EDefinitionKind::TypeAlias && !BuiltIn.AliasType.IsNullOrEmpty() && GetNormalType(BuiltIn.AliasType).Get()->Kind == ETypeKind::TypeType;
}

// Whether Call, a call where a type is written whose callee means several functions, may be of Function, one of them, by
// the count of its arguments, as ResolveOverloads matches the type of the arguments with that of the parameters
// (LSA:16165-16226): a tuple of as many elements as the function has parameters, but for those with a default; of one
// parameter any argument, but for a type parameter, which no tuple is a value of; of none no argument.
static bool MayBeCalleeByCount(IQueryContext& Context, const TQueryHandle<FDefinition>& Function, const VerseInc::CExprInvocation& Call)
{
	const FDefinition& Declaration = *Function.Get();
	const VerseInc::CExpressionBase* Node = IsSourceMember(Declaration) ? Declaration.Node.Get() : nullptr;
	const VerseInc::CExpressionBase* Definee = Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition
		? static_cast<const VerseInc::CExprDefinition&>(*Node).Element().Get() : nullptr;
	if (Definee == nullptr || Definee->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation || !Call.GetArgument()
		|| !static_cast<const VerseInc::CExprInvocation&>(*Definee).GetArgument())
	{
		return true;
	}
	const TArray<const VerseInc::CExpressionBase*> Parameters = GetTupleTypeElements(static_cast<const VerseInc::CExprInvocation&>(*Definee));
	const int32 NumArguments = GetTupleTypeElements(Call).Num();
	const int32 NumParameters = Parameters.Num();
	int32 NumRequired = 0;
	for (const VerseInc::CExpressionBase* Parameter : Parameters)
	{
		NumRequired += Parameter->GetNodeType() == VerseInc::EAstNodeType::Definition && static_cast<const VerseInc::CExprDefinition&>(*Parameter).Value() ? 0 : 1;
	}
	if (NumParameters == 0)
	{
		return NumArguments == 0;
	}
	if (NumParameters == 1)
	{
		// One argument, or the tuple of them: no value of a type parameter is a tuple, of no element either
		return NumArguments == 1 || (NumArguments == 0 && NumRequired == 0)
			|| !IsPlainTypeParameter(Context, GetFunctionScope(Context, Declaration.Node, Declaration.Scope), *Parameters[0]);
	}
	if (NumArguments == 1)
	{
		// An argument where a type is written is a type, which is no tuple
		return NumRequired <= 1;
	}
	return NumArguments >= NumRequired && NumArguments <= NumParameters;
}

// What Call, a super type of the class of a parametric type that is a call, is a call of: what its callee means, and of a
// name that means several functions those the count of the arguments leaves. False where it leaves more than one.
static bool GetBasesOfCall(IQueryContext& Context, const FTypeDeclarationWords& Words, const SAstNodeRef& Root, const TQueryHandle<FScope>& FunctionScope,
	const VerseInc::CExprInvocation& Call, TArray<TQueryHandle<FDefinition>>& OutBases)
{
	// The function a super type is a call of, and not what its arguments name
	FTypeNameWalk BaseWalk{Context, Words, Root};
	BaseWalk.AddTypeNames(*Call.GetCallee(), FunctionScope);
	TArray<TQueryHandle<FDefinition>> Named = GetNamedDefinitions(Context, BaseWalk);

	// The name that is called: the first of the walk, before those of its qualifier and context
	int32 NumLeft = 0;
	if (Call.GetCallee()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && BaseWalk.Names.Num() > 0
		&& BaseWalk.Names[0].Name == uLang::CUTF8String(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Call.GetCallee())._Symbol.GetText())
		&& (BaseWalk.Names[0].Identifier == nullptr || BaseWalk.Names[0].Identifier == &static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Call.GetCallee())))
	{
		const FTypeName& TypeName = BaseWalk.Names[0];
		const FIdentifierLookup Lookup = TypeName.Identifier != nullptr ? LookupIdentifier(Context, TypeName.Scope, *TypeName.Identifier, &LookupName) : LookupName(Context, TypeName.Scope, TypeName.Name);
		TArray<EDefinitionKind> Kinds;
		if (Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::MoreThanOne && GetSeveralDefinitionKinds(Context, Lookup.Resolved.Definitions, Kinds)
			&& !Kinds.ContainsByPredicate([](EDefinitionKind Kind) { return Kind != EDefinitionKind::Function; }))
		{
			for (const TQueryHandle<FDefinition>& Function : Lookup.Resolved.Definitions)
			{
				if (MayBeCalleeByCount(Context, Function, Call))
				{
					++NumLeft;
				}
				else
				{
					Named.Remove(Function);
				}
			}
		}
	}
	for (const TQueryHandle<FDefinition>& Base : Named)
	{
		OutBases.AddUnique(Base);
	}
	return NumLeft <= 1;
}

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
// The uses that close Component, a ring in the order of the source: those of its first definition in it, then in the same way
// those of each ring that is left among the others
void AddClosingReferences(const TArray<TArray<int32>>& References, TConstArrayView<int32> Component, TArray<TArray<int32>>& OutClosing)
{
	const int32 First = Component[0];
	for (const int32 Member : Component)
	{
		if (References[Member].Contains(First))
		{
			OutClosing[Member].Add(First);
		}
	}

	// What the others name of each other
	const TConstArrayView<int32> Rest = Component.RightChop(1);
	TArray<TArray<int32>> RestReferences;
	RestReferences.SetNum(Rest.Num());
	for (int32 RestIndex = 0; RestIndex < Rest.Num(); ++RestIndex)
	{
		for (const int32 Reference : References[Rest[RestIndex]])
		{
			const int32 ReferenceIndex = Rest.IndexOfByKey(Reference);
			if (ReferenceIndex != INDEX_NONE)
			{
				RestReferences[RestIndex].Add(ReferenceIndex);
			}
		}
	}

	const FRingSearch RestRings(RestReferences);
	for (const TArray<int32>& RestComponent : RestRings.Components)
	{
		if (RestComponent.Num() > 1 || RestReferences[RestComponent[0]].Contains(RestComponent[0]))
		{
			// A component is sorted: its definitions are in the order of the source, as those of Component are
			TArray<int32> Ring;
			for (const int32 RestIndex : RestComponent)
			{
				Ring.Add(Rest[RestIndex]);
			}
			AddClosingReferences(References, Ring, OutClosing);
		}
	}
}

// The snippets of Module and of the modules under it as written: a submodule is after the snippets that are before it, and
// with no places after every snippet
void AddSnippetsAsWritten(const FDesugaredModule& Module, TArray<TQueryHandle<FDesugaredSnippet>>& OutSnippets)
{
	int32 NumSnippets = 0;
	for (int32 SubmoduleIndex = 0; SubmoduleIndex < Module.Submodules.Num(); ++SubmoduleIndex)
	{
		const int32 Place = Module.SubmodulePlaces.IsValidIndex(SubmoduleIndex) ? FMath::Min(Module.SubmodulePlaces[SubmoduleIndex], Module.Snippets.Num()) : Module.Snippets.Num();
		for (; NumSnippets < Place; ++NumSnippets)
		{
			OutSnippets.Add(Module.Snippets[NumSnippets]);
		}
		AddSnippetsAsWritten(*Module.Submodules[SubmoduleIndex].Get(), OutSnippets);
	}
	for (; NumSnippets < Module.Snippets.Num(); ++NumSnippets)
	{
		OutSnippets.Add(Module.Snippets[NumSnippets]);
	}
}
} // namespace

// What a super type as it is written names, with no type made
enum class ESuperTypeName : uint8
{
	NotHandled,
	NoClass,
	BuiltInClass,
	Class,
};

// The class a super type written in Scope names, where it is a name or a call of a name: a class of a module, the function a
// class is the body of, or what an alias of one names
static ESuperTypeName GetSuperTypeName(IQueryContext& Context, const FTypeDeclarationWords& Words, const VerseInc::CExpressionBase& SuperType, TQueryHandle<FScope> Scope, TQueryHandle<FDefinition>& OutClass)
{
	const VerseInc::CExpressionBase* Expression = &SuperType;
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>> Aliases;
	for (;;)
	{
		const bool bCall = Expression->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation;
		const VerseInc::CExpressionBase* Head = bCall ? static_cast<const VerseInc::CExprInvocation&>(*Expression).GetCallee().Get() : Expression;
		if (Head == nullptr || Head->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			return ESuperTypeName::NotHandled;
		}
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Head);
		if (Identifier.Context() || Identifier.Qualifier())
		{
			return ESuperTypeName::NotHandled;
		}
		const FIdentifierLookup Lookup = LookupName(Context, Scope, uLang::CUTF8String(Identifier._Symbol.GetText()));
		if (FoundNothing(Lookup))
		{
			return ESuperTypeName::NoClass;
		}
		if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Definition)
		{
			return ESuperTypeName::NotHandled;
		}
		const TQueryHandle<FDefinition>& Named = Lookup.Resolved.Definition;
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!GetDefinitionKind(*Named.Get(), Words, Kind))
		{
			return ESuperTypeName::NotHandled;
		}
		if (IsBuiltIn(*Named.Get()))
		{
			return Kind == EDefinitionKind::Class ? ESuperTypeName::BuiltInClass : ESuperTypeName::NoClass;
		}
		switch (Kind)
		{
		case EDefinitionKind::Class:
		case EDefinitionKind::Function:
		{
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			if ((Kind == EDefinitionKind::Function) != bCall || GetClassMacroCall(Context, *Named.Get(), ClassKind) == nullptr)
			{
				return ESuperTypeName::NotHandled;
			}
			OutClass = Named;
			return ClassKind == EClassDefinitionKind::Class ? ESuperTypeName::Class : ESuperTypeName::NoClass;
		}
		case EDefinitionKind::TypeAlias:
		{
			const VerseInc::CExpressionBase* Aliased = bCall || Aliases.Contains(Named) ? nullptr : GetAliasedExpression(*Named.Get(), Words);
			if (Aliased == nullptr)
			{
				return ESuperTypeName::NotHandled;
			}
			Aliases.Add(Named);
			Expression = Aliased;
			Scope = Named.Get()->Scope;
			break;
		}
		case EDefinitionKind::Enumeration:
		case EDefinitionKind::Union:
			return ESuperTypeName::NoClass;
		case EDefinitionKind::Data:
		case EDefinitionKind::Enumerator:
		case EDefinitionKind::Module:
		case EDefinitionKind::ModuleAlias:
		case EDefinitionKind::TypeVariable:
		case EDefinitionKind::UnionVariant:
		default:
			return ESuperTypeName::NotHandled;
		}
	}
}

bool HasBuiltInSuperClassByName(IQueryContext& Context, const TQueryHandle<FDefinition>& Class, bool& bOutBuiltInSuperClass)
{
	const FTypeDeclarationWords& Words = *Context.GetQueryData<FTypeDeclarationWords>();
	bOutBuiltInSuperClass = false;

	TArray<TQueryHandle<FDefinition>, TInlineAllocator<16>> Visited;
	for (TQueryHandle<FDefinition> Current = Class; !Visited.Contains(Current);)
	{
		Visited.Add(Current);
		const FDefinition& Declaration = *Current.Get();
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		const VerseInc::CExprMacroCall* ClassMacro = GetClassMacroCall(Context, Declaration, ClassKind);
		if (ClassMacro == nullptr)
		{
			return false;
		}
		if (ClassKind != EClassDefinitionKind::Class || ClassMacro->Clauses().Num() < 2)
		{
			return true;
		}

		// The one super type that is a class. One that is no class is reported where the super types are made.
		const TQueryHandle<FScope> Scope = Declaration.Kind == EDeclarationKind::Function ? GetFunctionScope(Context, Declaration.Node, Declaration.Scope) : Declaration.Scope;
		TQueryHandle<FDefinition> SuperClass;
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperType : ClassMacro->Clauses()[0].Exprs())
		{
			TQueryHandle<FDefinition> Named;
			switch (GetSuperTypeName(Context, Words, *SuperType, Scope, Named))
			{
			case ESuperTypeName::NotHandled:
				return false;
			case ESuperTypeName::NoClass:
				break;
			case ESuperTypeName::BuiltInClass:
				// Every built-in class is `attribute` or has it as its super class
				bOutBuiltInSuperClass = true;
				return true;
			case ESuperTypeName::Class:
				if (!SuperClass.Identity.IsZero())
				{
					return false;
				}
				SuperClass = Named;
				break;
			default:
				return false;
			}
		}
		if (SuperClass.Identity.IsZero())
		{
			return true;
		}
		Current = SuperClass;
	}

	// A class that inherits from itself, which is reported where the inheritance is made
	return true;
}

bool IsVariantOfPlainUnion(const FDefinition& Definition)
{
	if (Definition.Kind != EDeclarationKind::UnionVariant || !IsSourceMember(Definition))
	{
		return false;
	}
	const FScope& UnionScope = *Definition.Scope.Get();
	return UnionScope.Kind == EScopeKind::Union && UnionScope.Parent.Get()->Kind != EScopeKind::Function;
}

TArray<TQueryHandle<FDefinition>> GetUnionVariantReferences(IQueryContext& Context, const TQueryHandle<FDefinition>& Union)
{
	const VerseInc::CExprMacroCall* UnionMacro = GetUnionMacroCall(Context, *Union.Get());
	check(UnionMacro != nullptr);
	FTypeNameWalk Walk{Context, *Context.GetQueryData<FTypeDeclarationWords>(), Union.Get()->Node};
	Walk.AddUnionTypeNames(*UnionMacro, Context.Execute(ScopeQuery, MakeUnionScopeKey(Union)));
	return GetNamedDefinitions(Context, Walk);
}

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

	// What the names of a walk mean
	const auto GetReferencesOf = [&Context, &Definitions](const TArray<TQueryHandle<FDefinition>>& NamedDefinitions)
	{
		TArray<int32> References;
		const auto AddReference = [&Definitions, &References](const TQueryHandle<FDefinition>& Named)
		{
			// A built-in definition or a module is none of Definitions
			const int32 ReferenceIndex = Algo::BinarySearch(Definitions, Named);
			if (ReferenceIndex != INDEX_NONE)
			{
				References.AddUnique(ReferenceIndex);
			}
		};
		for (const TQueryHandle<FDefinition>& Named : NamedDefinitions)
		{
			AddReference(Named);
			if (IsVariantOfPlainUnion(*Named.Get()))
			{
				// A variant that is not called is the function that makes its union of a payload: what reads its type reads
				// the value domain of the variant
				for (const TQueryHandle<FDefinition>& Payload : GetUnionVariantReferences(Context, Named.Get()->Scope.Get()->Type))
				{
					AddReference(Payload);
				}
			}
		}
		References.Sort();
		return References;
	};
	const auto GetReferences = [&Context, &GetReferencesOf](const FTypeNameWalk& Walk)
	{
		return GetReferencesOf(GetNamedDefinitions(Context, Walk));
	};

	// What the type expressions of each name, and the members of the class of each parametric type
	TArray<TArray<int32>> References;
	TArray<TArray<int32>> BodyReferences;
	TArray<TArray<int32>> ValueBodyReferences;
	TArray<TArray<int32>> SuperTypeReferences;
	TArray<TArray<int32>> BaseReferences;
	TArray<bool> bHasBody;
	TArray<bool> bSignatureReadsBody;
	TArray<bool> bBasesOpen;
	bBasesOpen.Init(false, Definitions.Num());
	References.SetNum(Definitions.Num());
	BodyReferences.SetNum(Definitions.Num());
	ValueBodyReferences.SetNum(Definitions.Num());
	SuperTypeReferences.SetNum(Definitions.Num());
	BaseReferences.SetNum(Definitions.Num());
	bHasBody.Init(false, Definitions.Num());
	bSignatureReadsBody.Init(false, Definitions.Num());
	for (int32 DefinitionIndex = 0; DefinitionIndex < Definitions.Num(); ++DefinitionIndex)
	{
		const FDefinition& Declaration = *Definitions[DefinitionIndex].Get();

		FTypeNameWalk Walk{Context, Words, Declaration.Node};
		if (Declaration.Kind == EDeclarationKind::Function)
		{
			// The signature, which FunctionSignatureQuery analyzes in the function's scope
			const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
			check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
			const VerseInc::CExprDefinition& Function = static_cast<const VerseInc::CExprDefinition&>(*Node);
			Walk.AddFunctionTypeNames(Function, Declaration.Scope);

			// As the task AnalyzeFunctionDefinition keeps for the body of a function with no return type
			// (_DeferredFunctionBodyTasks), of a body that is a class
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			if (const VerseInc::CExprMacroCall* ClassMacro = !Function.ValueDomain() && Function.Value() ? GetClassMacroCall(Declaration, Words, ClassKind) : nullptr)
			{
				FTypeNameWalk BodyWalk{Context, Words, Declaration.Node};
				BodyWalk.AddClassTypeNames(*ClassMacro, GetFunctionScope(Context, Declaration.Node, Declaration.Scope), true);
				BodyReferences[DefinitionIndex] = GetReferences(BodyWalk);
				FTypeNameWalk ValueBodyWalk{Context, Words, Declaration.Node};
				ValueBodyWalk.AddClassTypeNames(*ClassMacro, GetFunctionScope(Context, Declaration.Node, Declaration.Scope), false);
				ValueBodyReferences[DefinitionIndex] = GetReferences(ValueBodyWalk);
				bHasBody[DefinitionIndex] = true;
				if (ClassKind != EClassDefinitionKind::Struct && ClassMacro->Clauses().Num() > 1)
				{
					// The super types, which are analyzed with the body too
					FTypeNameWalk SuperTypeWalk{Context, Words, Declaration.Node};
					TArray<TQueryHandle<FDefinition>> Bases;
					for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperType : ClassMacro->Clauses()[0].Exprs())
					{
						SuperTypeWalk.AddTypeNames(*SuperType, GetFunctionScope(Context, Declaration.Node, Declaration.Scope));
						if (SuperType->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation
							&& !GetBasesOfCall(Context, Words, Declaration.Node, GetFunctionScope(Context, Declaration.Node, Declaration.Scope), static_cast<const VerseInc::CExprInvocation&>(*SuperType), Bases))
						{
							bBasesOpen[DefinitionIndex] = true;
						}
					}
					SuperTypeReferences[DefinitionIndex] = GetReferences(SuperTypeWalk);
					BaseReferences[DefinitionIndex] = GetReferencesOf(Bases);
				}
			}
			else if (const VerseInc::CExprMacroCall* UnionMacro = GetUnionMacroCall(Context, Declaration))
			{
				FTypeNameWalk BodyWalk{Context, Words, Declaration.Node};
				BodyWalk.AddUnionTypeNames(*UnionMacro, Context.Execute(ScopeQuery, MakeUnionScopeKey(Definitions[DefinitionIndex])));
				BodyReferences[DefinitionIndex] = GetReferences(BodyWalk);
				ValueBodyReferences[DefinitionIndex] = BodyReferences[DefinitionIndex];
				bHasBody[DefinitionIndex] = true;
			}
			else if (const VerseInc::CExpressionBase* Body = GetReturnTypeBody(Context, Declaration))
			{
				// Of a body that is no class: FunctionSignatureQuery reads the function's return type of it, a type expression
				// in the function's scope
				FTypeNameWalk BodyWalk{Context, Words, Declaration.Node};
				BodyWalk.AddTypeNames(*Body, GetFunctionScope(Context, Declaration.Node, Declaration.Scope));
				BodyReferences[DefinitionIndex] = GetReferences(BodyWalk);
				bHasBody[DefinitionIndex] = true;
				bSignatureReadsBody[DefinitionIndex] = true;
			}
			else if (const VerseInc::CExpressionBase* ClassName = GetConstructedClassName(Context, Declaration))
			{
				// Of a constructor function: FunctionSignatureQuery reads its return types of the name of the archetype
				// its body is, a type expression in the function's scope
				Walk.AddTypeNames(*ClassName, GetFunctionScope(Context, Declaration.Node, Declaration.Scope));
			}
			else if (const VerseInc::CExprMacroCall* Archetype = GetConstructedInstanceArchetype(Context, Declaration))
			{
				// Of a constructor function whose body is the archetype of a call: the name and the first clause
				const TQueryHandle<FScope> FunctionScope = GetFunctionScope(Context, Declaration.Node, Declaration.Scope);
				Walk.AddTypeNames(*Archetype->Name(), FunctionScope);
				for (const uLang::TSRef<VerseInc::CExpressionBase>& Argument : Archetype->Clauses()[0].Exprs())
				{
					Walk.AddTypeNames(*Argument, FunctionScope);
				}
			}
		}
		else if (Declaration.Kind == EDeclarationKind::Data)
		{
			// The value domain, which DataDefinitionTypeQuery asks the type of
			const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
			check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
			Walk.AddDefinitionTypeNames(static_cast<const VerseInc::CExprDefinition&>(*Node), Declaration.Scope);
		}
		else if (const VerseInc::CExpressionBase* Aliased = GetAliasedExpression(Declaration, Words))
		{
			// What DeclaredTypeQuery asks the type of. Of a class or enum it reads nothing.
			Walk.AddTypeNames(*Aliased, Declaration.Scope);
		}
		References[DefinitionIndex] = GetReferences(Walk);
	}

	const FRingSearch Rings(References);
	const FRingSearch BaseRings(BaseReferences);

	// The same with the classes of the parametric types, each a place after the definitions: a use of a function runs its
	// body's task (Instantiate), its own type task does not
	const int32 NumDefinitions = Definitions.Num();
	TArray<TArray<int32>> PlaceReferences;
	PlaceReferences.SetNum(2 * NumDefinitions);
	for (int32 PlaceIndex = 0; PlaceIndex < 2 * NumDefinitions; ++PlaceIndex)
	{
		if (PlaceIndex < NumDefinitions && bSignatureReadsBody[PlaceIndex])
		{
			PlaceReferences[PlaceIndex].Add(NumDefinitions + PlaceIndex);
		}
		for (const int32 Reference : PlaceIndex < NumDefinitions ? References[PlaceIndex] : BodyReferences[PlaceIndex - NumDefinitions])
		{
			PlaceReferences[PlaceIndex].Add(Reference);
			if (bHasBody[Reference])
			{
				PlaceReferences[PlaceIndex].Add(NumDefinitions + Reference);
			}
		}
	}
	const FRingSearch BodyRings(PlaceReferences);

	// The same with the super types of the classes, and with nothing followed from data: the legacy compiler analyzes the
	// type of data by no use of it, and what its type leads to is analyzed with no body that names the data running
	TArray<TArray<int32>> SuperTypePlaceReferences = PlaceReferences;
	for (int32 DefinitionIndex = 0; DefinitionIndex < NumDefinitions; ++DefinitionIndex)
	{
		if (Definitions[DefinitionIndex].Get()->Kind == EDeclarationKind::Data)
		{
			SuperTypePlaceReferences[DefinitionIndex].Reset();
		}
		for (const int32 Reference : SuperTypeReferences[DefinitionIndex])
		{
			SuperTypePlaceReferences[NumDefinitions + DefinitionIndex].Add(Reference);
			if (bHasBody[Reference])
			{
				SuperTypePlaceReferences[NumDefinitions + DefinitionIndex].Add(NumDefinitions + Reference);
			}
		}
	}
	const FRingSearch SuperTypeBodyRings(SuperTypePlaceReferences);

	// The same with no signature of a method of a class: what puts the function of a class in a ring of the legacy compiler
	TArray<TArray<int32>> ValuePlaceReferences;
	ValuePlaceReferences.SetNum(2 * NumDefinitions);
	for (int32 PlaceIndex = 0; PlaceIndex < 2 * NumDefinitions; ++PlaceIndex)
	{
		const auto AddReferences = [&ValuePlaceReferences, &bHasBody, PlaceIndex, NumDefinitions](const TArray<int32>& PlaceReferenceList)
		{
			for (const int32 Reference : PlaceReferenceList)
			{
				ValuePlaceReferences[PlaceIndex].Add(Reference);
				if (bHasBody[Reference])
				{
					ValuePlaceReferences[PlaceIndex].Add(NumDefinitions + Reference);
				}
			}
		};
		if (PlaceIndex < NumDefinitions)
		{
			if (bSignatureReadsBody[PlaceIndex])
			{
				ValuePlaceReferences[PlaceIndex].Add(NumDefinitions + PlaceIndex);
			}
			if (Definitions[PlaceIndex].Get()->Kind != EDeclarationKind::Data)
			{
				AddReferences(References[PlaceIndex]);
			}
		}
		else
		{
			const int32 BodyIndex = PlaceIndex - NumDefinitions;
			AddReferences(bSignatureReadsBody[BodyIndex] ? BodyReferences[BodyIndex] : ValueBodyReferences[BodyIndex]);
			AddReferences(SuperTypeReferences[BodyIndex]);
		}
	}
	const FRingSearch ValueBodyRings(ValuePlaceReferences);

	// The order of the source: the packages in the order of the project, the snippets of each as written, and of one snippet
	// the order of its definitions
	TArray<TQueryHandle<FDesugaredSnippet>> Snippets;
	const auto GetSourcePlace = [&Context, &Project, &Definitions, &Snippets](int32 DefinitionIndex)
	{
		if (Snippets.IsEmpty())
		{
			for (const TQueryHandle<FDesugaredPackage>& Package : Context.Execute(ProjectModulesQuery, Project).Get()->Packages)
			{
				if (!Package.Get()->RootModule.IsNullOrEmpty())
				{
					AddSnippetsAsWritten(*Package.Get()->RootModule.Get(), Snippets);
				}
			}
		}

		TQueryHandle<FScope> Snippet = Definitions[DefinitionIndex].Get()->Scope;
		while (Snippet.Get()->Kind != EScopeKind::Snippet)
		{
			Snippet = Snippet.Get()->Parent;
		}
		const FDefinitionOrdinal& Ordinal = *Context.Execute(DefinitionOrdinalQuery, Definitions[DefinitionIndex]).Get();
		return MakeTuple(Snippets.IndexOfByKey(Snippet.Get()->Snippet), Ordinal.Member, Ordinal.Node, DefinitionIndex);
	};

	// A component of one is a ring only if the definition names itself
	const auto IsRing = [&References, &Rings](int32 DefinitionIndex)
	{
		return Rings.Components[Rings.ComponentIndices[DefinitionIndex]].Num() > 1 || References[DefinitionIndex].Contains(DefinitionIndex);
	};

	// Each ring in the order of the source, and the uses that close it. A ring that has data is closed nowhere: the use the
	// legacy compiler makes an error of there is by its order of work (GetDataUse).
	TArray<TArray<int32>> SourceRings;
	TArray<TArray<int32>> Closing;
	SourceRings.SetNum(Rings.Components.Num());
	Closing.SetNum(NumDefinitions);
	for (int32 ComponentIndex = 0; ComponentIndex < Rings.Components.Num(); ++ComponentIndex)
	{
		if (!IsRing(Rings.Components[ComponentIndex][0]))
		{
			continue;
		}
		TArray<int32>& Ring = SourceRings[ComponentIndex];
		Ring = Rings.Components[ComponentIndex];
		Algo::SortBy(Ring, GetSourcePlace);
		if (!Ring.ContainsByPredicate([&Definitions](int32 MemberIndex) { return Definitions[MemberIndex].Get()->Kind == EDeclarationKind::Data; }))
		{
			AddClosingReferences(References, Ring, Closing);
		}
	}

	FProjectTypeDependencies Result;
	for (int32 DefinitionIndex = 0; DefinitionIndex < NumDefinitions; ++DefinitionIndex)
	{
		if (References[DefinitionIndex].IsEmpty() && BodyReferences[DefinitionIndex].IsEmpty() && SuperTypeReferences[DefinitionIndex].IsEmpty())
		{
			continue;
		}

		FTypeDependencies Dependencies;
		TArray<int32> AllReferences = References[DefinitionIndex];
		for (const int32 ReferenceIndex : BodyReferences[DefinitionIndex])
		{
			AllReferences.AddUnique(ReferenceIndex);
		}
		AllReferences.Sort();
		for (const int32 ReferenceIndex : AllReferences)
		{
			Dependencies.References.Add(Definitions[ReferenceIndex]);
		}

		const TArray<int32>& Ring = SourceRings[Rings.ComponentIndices[DefinitionIndex]];
		for (const int32 MemberIndex : Ring)
		{
			Dependencies.Ring.Add(Definitions[MemberIndex]);
		}
		Closing[DefinitionIndex].Sort();
		for (const int32 ReferenceIndex : Closing[DefinitionIndex])
		{
			Dependencies.Closing.Add(Definitions[ReferenceIndex]);
		}

		// The definitions in the component of a place: a body is none. The definition itself where its signature reads a
		// body that names it.
		for (const int32 PlaceIndex : BodyRings.Components[BodyRings.ComponentIndices[DefinitionIndex]])
		{
			const bool bNamesItself = PlaceIndex == DefinitionIndex && bSignatureReadsBody[DefinitionIndex] && BodyReferences[DefinitionIndex].Contains(DefinitionIndex);
			if (PlaceIndex < NumDefinitions && (PlaceIndex != DefinitionIndex || bNamesItself) && !Ring.Contains(PlaceIndex))
			{
				Dependencies.BodyRing.Add(Definitions[PlaceIndex]);
			}
		}
		for (const int32 PlaceIndex : BodyRings.Components[BodyRings.ComponentIndices[NumDefinitions + DefinitionIndex]])
		{
			if (PlaceIndex < NumDefinitions)
			{
				Dependencies.RingOfBody.Add(Definitions[PlaceIndex]);
			}
		}
		TArray<int32> BodiesOfRing;
		for (const int32 PlaceIndex : SuperTypeBodyRings.Components[SuperTypeBodyRings.ComponentIndices[NumDefinitions + DefinitionIndex]])
		{
			const int32 BodyIndex = PlaceIndex - NumDefinitions;
			if (BodyIndex >= 0 && (BodyIndex != DefinitionIndex || BodyReferences[DefinitionIndex].Contains(DefinitionIndex) || SuperTypeReferences[DefinitionIndex].Contains(DefinitionIndex)))
			{
				BodiesOfRing.Add(BodyIndex);
			}
		}
		BodiesOfRing.Sort();
		for (const int32 BodyIndex : BodiesOfRing)
		{
			Dependencies.BodiesOfRing.Add(Definitions[BodyIndex]);
			if (ValueBodyRings.ComponentIndices[NumDefinitions + BodyIndex] == ValueBodyRings.ComponentIndices[NumDefinitions + DefinitionIndex])
			{
				Dependencies.BodiesOfValueRing.Add(Definitions[BodyIndex]);
			}
		}

		TArray<int32> RingBodies;
		for (const int32 PlaceIndex : SuperTypeBodyRings.Components[SuperTypeBodyRings.ComponentIndices[DefinitionIndex]])
		{
			if (PlaceIndex >= NumDefinitions)
			{
				RingBodies.Add(PlaceIndex - NumDefinitions);
			}
		}
		RingBodies.Sort();
		for (const int32 BodyIndex : RingBodies)
		{
			Dependencies.RingBodies.Add(Definitions[BodyIndex]);
		}

		TArray<int32> BasesOfRing = BaseRings.Components[BaseRings.ComponentIndices[DefinitionIndex]];
		BasesOfRing.Remove(DefinitionIndex);
		BasesOfRing.Sort();
		Dependencies.bBasesOfRingOpen = bBasesOpen[DefinitionIndex];
		for (const int32 BaseIndex : BasesOfRing)
		{
			Dependencies.BasesOfRing.Add(Definitions[BaseIndex]);
			Dependencies.bBasesOfRingOpen = Dependencies.bBasesOfRingOpen || bBasesOpen[BaseIndex];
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

// Whether Node is a name with no qualifier, context or attributes, or an array, map or option former of such
static bool IsNameOrTypeFormer(const VerseInc::CAstNode& Node)
{
	const VerseInc::EAstNodeType NodeType = Node.GetNodeType();
	if (NodeType == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node);
		return !Identifier.Context() && !Identifier.Qualifier() && !Identifier.HasAttributes();
	}
	if (NodeType != VerseInc::EAstNodeType::Invoke_ArrayFormer && NodeType != VerseInc::EAstNodeType::Invoke_MapFormer && NodeType != VerseInc::EAstNodeType::Invoke_OptionFormer)
	{
		return false;
	}
	bool bAll = true;
	Node.VisitChildrenLambda([&bAll](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bAll = bAll && IsNameOrTypeFormer(Child);
	});
	return bAll;
}

void MemberTypeReadsQuery(IQueryContext& Context, TOutputHandle<FMemberTypeReads> OutHandle, TQueryHandle<FDefinition> Member)
{
	FMemberTypeReads Result;

	const FDefinition& Declaration = *Member.Get();
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	const VerseInc::CExpressionBase* ValueDomain = Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition
		? static_cast<const VerseInc::CExprDefinition&>(*Node).ValueDomain().Get() : nullptr;
	if (ValueDomain != nullptr && IsSourceMember(Declaration) && Declaration.Scope.Get()->Kind == EScopeKind::Class && IsNameOrTypeFormer(*ValueDomain))
	{
		FTypeNameWalk Walk{Context, *Context.GetQueryData<FTypeDeclarationWords>(), Declaration.Node};
		Walk.AddTypeNames(*ValueDomain, Declaration.Scope);

		// What each name means, resolved as AnalyzeTypeExpression resolves a name
		Result.bTypesAndMembersOnly = true;
		for (const FTypeName& TypeName : Walk.Names)
		{
			const FIdentifierLookup Lookup = LookupName(Context, TypeName.Scope, TypeName.Name);
			if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Definition)
			{
				Result.bTypesAndMembersOnly = false;
				break;
			}
			const FDefinition& Found = *Lookup.Resolved.Definition.Get();
			const bool bClassMember = IsSourceMember(Found) && !IsLocal(Found) && Found.Scope.Get()->Kind == EScopeKind::Class;
			const bool bType = IsSourceMember(Found) && Found.Kind == EDeclarationKind::TypeDefinition;
			if (!IsBuiltIn(Found) && !bClassMember && !bType)
			{
				// A function, a type alias, data of a module or a module: what its type reads is not followed
				Result.bTypesAndMembersOnly = false;
				break;
			}
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

bool AreUnionPayloadsApart(IQueryContext& Context, const TQueryHandle<FDefinition>& Union, const TQueryHandle<FDefinition>& Running)
{
	const FTypeDeclarationWords& Words = *Context.GetQueryData<FTypeDeclarationWords>();

	// The unions the value domains lead to, each followed once
	TArray<TQueryHandle<FDefinition>> Unions;
	Unions.Add(Union);
	for (int32 UnionIndex = 0; UnionIndex < Unions.Num(); ++UnionIndex)
	{
		const TQueryHandle<FDefinition> Followed = Unions[UnionIndex];
		if (Followed == Running)
		{
			return false;
		}

		FTypeNameWalk Walk{Context, Words, Followed.Get()->Node};
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Followed).Get()->Members)
		{
			const FDefinition& Variant = *Member.Definition.Get();
			Walk.AddTypeNames(*static_cast<const VerseInc::CExprDefinition&>(*Variant.Node.Get()).ValueDomain(), Variant.Scope);
		}
		for (const FTypeName& TypeName : Walk.Names)
		{
			const FIdentifierLookup Lookup = TypeName.Identifier != nullptr ? LookupIdentifier(Context, TypeName.Scope, *TypeName.Identifier, &LookupName) : LookupName(Context, TypeName.Scope, TypeName.Name);
			if (Lookup.Kind != EIdentifierLookupKind::Scope)
			{
				return false;
			}
			if (Lookup.Resolved.Kind == EResolvedKind::Nothing)
			{
				// An error
				continue;
			}
			if (Lookup.Resolved.Kind != EResolvedKind::Definition)
			{
				return false;
			}

			const TQueryHandle<FDefinition>& Named = Lookup.Resolved.Definition;
			if (!IsSourceMember(*Named.Get()))
			{
				continue;
			}
			EDefinitionKind Kind = EDefinitionKind::Data;
			if (Named.Get()->Kind != EDeclarationKind::TypeDefinition || !GetDefinitionKind(Context, *Named.Get(), Kind))
			{
				return false;
			}
			if (Kind == EDefinitionKind::Union)
			{
				if (GetUnionMacroCall(Context, *Named.Get()) != nullptr)
				{
					Unions.AddUnique(Named);
				}
			}
			else if (Kind != EDefinitionKind::Class && Kind != EDefinitionKind::Enumeration)
			{
				// A type alias, whose type is that of another expression
				return false;
			}
		}
	}
	return true;
}
